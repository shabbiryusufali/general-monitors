/*
 * moncore.h - shared core of the general-monitors family
 *             (netmon, gpumon, diskmon, usbmon, sensormon)
 *
 * Everything that isn't specific to one tool lives here: settings from
 * config file / environment / command line, the interactive ncurses
 * display, --plain, --once, --daemon (daily text/JSON/CSV logs with
 * retention and compression, systemd journal), --replay and alerts.
 *
 * The canonical copy is common/moncore.h in the general-monitors
 * repository; each tool repository carries an identical copy in src/ so
 * it builds on its own. Change it there, then run scripts/sync-common.sh.
 *
 * A tool defines PROGNAME, ENVPREFIX and TOOL_TITLE, includes this file,
 * and provides `static const Tool g_tool`. See any src/<tool>.c.
 *
 * License: do whatever you want with it (see LICENSE).
 */
#ifndef MONCORE_H
#define MONCORE_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/* Newer glibc redirects strtol/sscanf to C23 variants that only exist in
 * glibc >= 2.38, which would needlessly stop the packages installing on
 * Ubuntu 22.04 / Debian 12. We don't use the C23 "0b" syntax. */
#include <features.h>
#undef __GLIBC_USE_C2X_STRTOL
#define __GLIBC_USE_C2X_STRTOL 0
#undef __GLIBC_USE_C23_STRTOL
#define __GLIBC_USE_C23_STRTOL 0

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <langinfo.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>
#ifdef USE_NCURSES
#include <ncurses.h>
#endif

/* Not every tool uses every helper. */
#pragma GCC diagnostic ignored "-Wunused-function"

#ifndef VERSION
#define VERSION "0.0.0-unversioned"
#endif
#ifndef SYSCONFDIR
#define SYSCONFDIR "/etc"
#endif
#define SYSTEM_CONFIG    SYSCONFDIR "/" PROGNAME "/" PROGNAME ".conf"
#define DEFAULT_LOGDIR   "/var/log/" PROGNAME
#define FALLBACK_LOGDIR  ".local/share/" PROGNAME
#ifndef JOURNAL_SOCKET
#define JOURNAL_SOCKET   "/run/systemd/journal/socket"
#endif
#define MAX_INTERVAL     (366L * 86400L)
#define HIST_LEN         60
#define MAX_HIST         64
#define MAX_METRICS      64
#define MAX_ALERTS       32
#define MAX_EVENTS       12
#define PRINTF(a, b)     __attribute__((format(printf, a, b)))

/* ---------------------------------------------------------------------
 * Strings
 * ------------------------------------------------------------------- */

static void copy_str(char *dst, size_t len, const char *src)
{
    if (len == 0) return;
    size_t n = src ? strlen(src) : 0;
    if (n >= len) n = len - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = '\0';
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
    return s;
}

static int all_digits(const char *s)
{
    if (!*s) return 0;
    for (; *s; s++) if (!isdigit((unsigned char)*s)) return 0;
    return 1;
}

/* Length of the valid UTF-8 sequence at s, or 0 if there isn't one. */
static int utf8_len(const unsigned char *s)
{
    if (s[0] < 0x80) return 1;
    int n = s[0] >= 0xC2 && s[0] <= 0xDF ? 2 : (s[0] & 0xF0) == 0xE0 ? 3 :
            s[0] >= 0xF0 && s[0] <= 0xF4 ? 4 : 0;
    for (int i = 1; i < n; i++) if ((s[i] & 0xC0) != 0x80) return 0;
    if (n == 3 && ((s[0] == 0xE0 && s[1] < 0xA0) || (s[0] == 0xED && s[1] > 0x9F))) return 0;
    if (n == 4 && ((s[0] == 0xF0 && s[1] < 0x90) || (s[0] == 0xF4 && s[1] > 0x8F))) return 0;
    return n;
}

/* Process names, mount points and USB strings are chosen by others.
 * Control characters (terminal escapes, newlines that could forge log
 * lines) and invalid UTF-8 become '?' before they're shown or logged. */
static char *sanitize(char *str)
{
    unsigned char *s = (unsigned char *)str;
    while (*s) {
        int n = utf8_len(s);
        if (n == 0 || *s < 0x20 || *s == 0x7f) { *s++ = '?'; continue; }
        if (n == 2 && s[0] == 0xC2 && s[1] < 0xA0) { s[0] = s[1] = '?'; }  /* C1 controls */
        s += n;
    }
    return str;
}

/* ---------------------------------------------------------------------
 * /proc and /sys access. <PREFIX>_SYSROOT (used by the tests) prefixes
 * every path so fixture trees can stand in for a real kernel.
 * ------------------------------------------------------------------- */

static char g_sysroot[256] = "";

static void root_path(char *out, size_t len, const char *path)
{
    int n = snprintf(out, len, "%s%s", g_sysroot, path);
    if (n < 0 || (size_t)n >= len) out[0] = '\0';   /* open fails with ENOENT */
}

static FILE *root_fopen(const char *path)
{
    char p[PATH_MAX];
    root_path(p, sizeof(p), path);
    return fopen(p, "re");
}

static DIR *root_opendir(const char *path)
{
    char p[PATH_MAX];
    root_path(p, sizeof(p), path);
    return opendir(p);
}

/* First line of a file, trimmed and sanitized. The path is a format. */
PRINTF(3, 4) static int read_line(char *buf, size_t len, const char *fmt, ...)
{
    char path[PATH_MAX], p[PATH_MAX];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(path, sizeof(path), fmt, ap);
    va_end(ap);
    buf[0] = '\0';
    root_path(p, sizeof(p), path);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, len - 1);
    close(fd);
    if (n < 0) { buf[0] = '\0'; return -1; }
    buf[n] = '\0';
    buf[strcspn(buf, "\n")] = '\0';
    char *t = trim(buf);
    memmove(buf, t, strlen(t) + 1);
    sanitize(buf);
    return 0;
}

/* A number from a file, or NAN. */
PRINTF(1, 2) static double read_num(const char *fmt, ...)
{
    char path[PATH_MAX], buf[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(path, sizeof(path), fmt, ap);
    va_end(ap);
    if (read_line(buf, sizeof(buf), "%s", path) != 0) return NAN;
    char *end;
    double v = strtod(buf, &end);
    return end == buf || !isfinite(v) ? NAN : v;
}

static int path_exists(const char *path)
{
    char p[PATH_MAX];
    root_path(p, sizeof(p), path);
    return access(p, F_OK) == 0;
}

static void proc_name(int pid, char *buf, size_t len)
{
    if (read_line(buf, len, "/proc/%d/comm", pid) != 0 || !buf[0]) copy_str(buf, len, "?");
}

/* Last component of a symlink's target, e.g. a device's driver name. */
PRINTF(3, 4) static int link_base(char *buf, size_t len, const char *fmt, ...)
{
    char path[PATH_MAX], p[PATH_MAX], target[PATH_MAX];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(path, sizeof(path), fmt, ap);
    va_end(ap);
    root_path(p, sizeof(p), path);
    ssize_t n = readlink(p, target, sizeof(target) - 1);
    if (n <= 0) { buf[0] = '\0'; return -1; }
    target[n] = '\0';
    char *slash = strrchr(target, '/');
    copy_str(buf, len, slash ? slash + 1 : target);
    sanitize(buf);
    return 0;
}

typedef struct { char (*v)[64]; int n; } Names;

static int ver_cmp(const void *a, const void *b) { return strverscmp(a, b); }

/* Entries of a directory that start with prefix, in natural order
 * (card2 before card10). Free .v when done. */
PRINTF(2, 3) static Names dir_names(const char *prefix, const char *fmt, ...)
{
    Names out = { NULL, 0 };
    char path[PATH_MAX];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(path, sizeof(path), fmt, ap);
    va_end(ap);
    DIR *d = root_opendir(path);
    if (!d) return out;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.' || strncmp(e->d_name, prefix, strlen(prefix)) != 0 || strlen(e->d_name) > 63) continue;
        char (*v)[64] = realloc(out.v, (size_t)(out.n + 1) * sizeof(*v));
        if (!v) break;
        out.v = v;
        copy_str(out.v[out.n++], 64, e->d_name);
    }
    closedir(d);
    if (out.n) qsort(out.v, (size_t)out.n, sizeof(*out.v), ver_cmp);
    return out;
}

/* Names from /usr/share/misc/{pci,usb}.ids, when installed. Both files
 * list "vvvv  Vendor" lines, each followed by "\tdddd  Device" lines. */
static void ids_lookup(const char *file, const char *vendor, const char *device,
                       char *vname, size_t vlen, char *dname, size_t dlen)
{
    char line[512];
    vname[0] = dname[0] = '\0';
    if (strlen(vendor) != 4 || strlen(device) != 4) return;
    FILE *f = root_fopen(file);
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        if (!vname[0]) {
            if (strncasecmp(line, vendor, 4) == 0 && line[4] == ' ') copy_str(vname, vlen, sanitize(trim(line + 5)));
            continue;
        }
        if (line[0] == '#' || line[0] == '\n') continue;
        if (line[0] != '\t') break;
        if (strncasecmp(line + 1, device, 4) == 0 && line[5] == ' ') { copy_str(dname, dlen, sanitize(trim(line + 6))); break; }
    }
    fclose(f);
}

static double mono_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* Rate between two counter readings; 0 if the counter was reset. */
static double rate(unsigned long long prev, unsigned long long cur, double secs)
{
    return cur >= prev && secs > 0 ? (double)(cur - prev) / secs : 0.0;
}

/* ---------------------------------------------------------------------
 * Formatting
 * ------------------------------------------------------------------- */

static const char *human_bytes(double v, char *buf, size_t len)
{
    static const char *const u[] = { "B", "KiB", "MiB", "GiB", "TiB", "PiB" };
    int i = 0;
    if (isnan(v)) { copy_str(buf, len, "-"); return buf; }
    while (fabs(v) >= 1024.0 && i < 5) { v /= 1024.0; i++; }
    snprintf(buf, len, i == 0 ? "%.0f %s" : "%.1f %s", v, u[i]);
    return buf;
}

static const char *human_rate(double v, char *buf, size_t len)
{
    char b[32];
    snprintf(buf, len, isnan(v) ? "%s" : "%s/s", human_bytes(v, b, sizeof(b)));
    return buf;
}

static void format_interval(long secs, char *buf, size_t len)
{
    if (secs >= 86400 && secs % 86400 == 0) snprintf(buf, len, "%ldd", secs / 86400);
    else if (secs >= 3600 && secs % 3600 == 0) snprintf(buf, len, "%ldh", secs / 3600);
    else if (secs >= 60 && secs % 60 == 0) snprintf(buf, len, "%ldm", secs / 60);
    else snprintf(buf, len, "%lds", secs);
}

static const char *format_duration(double secs, char *buf, size_t len)
{
    long s = (long)secs, d = s / 86400, h = s / 3600 % 24, m = s / 60 % 60;
    if (d > 0) snprintf(buf, len, "%ldd %ldh %ldm", d, h, m);
    else if (h > 0) snprintf(buf, len, "%ldh %ldm %lds", h, m, s % 60);
    else snprintf(buf, len, "%ldm %lds", m, s % 60);
    return buf;
}

static void time_str(time_t t, const char *fmt, char *buf, size_t len)
{
    struct tm tm;
    localtime_r(&t, &tm);
    if (strftime(buf, len, fmt, &tm) == 0) buf[0] = '\0';
}

/* ---------------------------------------------------------------------
 * Settings: defaults < config file < <PREFIX>_* environment < options.
 * One table drives the config file, the environment, option parsing and
 * --help, so they can't disagree.
 * ------------------------------------------------------------------- */

enum { FMT_TEXT, FMT_JSON, FMT_CSV };
enum { TARGET_FILE = 1, TARGET_JOURNAL = 2 };
typedef enum { ST_INTERVAL, ST_DURATION, ST_INT, ST_NUM, ST_SIZE, ST_BOOL, ST_STR, ST_FORMAT, ST_TARGET } SetType;

typedef struct {
    const char *key;            /* without the ENVPREFIX_ */
    char shrt;                  /* 0 = none */
    const char *lng, *arg, *help;
    SetType type;
    void *ptr;
    double min, max;            /* ST_STR: max is the buffer size */
} Setting;

static struct {
    long interval;
    char logdir[1024];
    int retention_days, compress_days;
    int format, target, top_n;
    long alert_secs;
    char alert_cmd[1024];
} g_cfg = { .interval = 5, .retention_days = 30, .compress_days = 0, .format = FMT_TEXT,
            .target = TARGET_FILE, .top_n = 10 };

static const Setting kCoreSettings[] = {
    { "INTERVAL", 'i', "interval", "INTERVAL", "Refresh/log interval: seconds, or 5s, 5m, 1h, 1d (default 5s)",
      ST_INTERVAL, &g_cfg.interval, 0, 0 },
    { "FORMAT", 'f', "format", "FMT", "text, json or csv, for --once and log files (default text)",
      ST_FORMAT, &g_cfg.format, 0, 0 },
    { "TOP", 't', "top", "N", "Rows in \"top\" lists, 0 disables them (default 10)",
      ST_INT, &g_cfg.top_n, 0, 100 },
    { "ALERT_DURATION", 'A', "alert-duration", "DUR", "How long a condition must last before it alerts (default 0)",
      ST_DURATION, &g_cfg.alert_secs, 0, 0 },
    { "ALERT_CMD", 0, "alert-cmd", "CMD", "Shell command the daemon runs when an alert is raised or cleared",
      ST_STR, g_cfg.alert_cmd, 0, sizeof(g_cfg.alert_cmd) },
    { "LOG_DIR", 'l', "log-dir", "DIR", "Daily log directory (default " DEFAULT_LOGDIR ")",
      ST_STR, g_cfg.logdir, 0, sizeof(g_cfg.logdir) },
    { "LOG_RETENTION_DAYS", 'r', "log-retention-days", "N", "Delete logs older than N days, 0 keeps them (default 30)",
      ST_INT, &g_cfg.retention_days, 0, 1000000 },
    { "COMPRESS_AFTER_DAYS", 'z', "compress-after-days", "N", "gzip logs at least N days old, 0 = never (default 0)",
      ST_INT, &g_cfg.compress_days, 0, 1000000 },
    { "LOG_TARGET", 'T', "log-target", "TARGET", "file, journal or both (default file)",
      ST_TARGET, &g_cfg.target, 0, 0 },
    { 0 }
};

/* ---------------------------------------------------------------------
 * The report: what a tool fills in for each sample. Lines are for
 * people (every text mode renders the same ones); metrics are the flat,
 * stable numbers used for JSON, CSV and the journal.
 * ------------------------------------------------------------------- */

enum { SEV_NONE, SEV_OK, SEV_WARN, SEV_CRIT, SEV_DIM };
enum { L_TITLE, L_TEXT, L_HEAD, L_BAR, L_KV, L_SPARK };

typedef struct {
    int type, sev;
    double pct;
    char label[32];
    char text[320];
    unsigned char spark[HIST_LEN];
    int nspark;
} Line;

typedef struct {
    Line *v;
    int n, cap;
    int fresh;                  /* first build for this sample: record history, alerts */
    time_t ts;
    struct { const char *name; double val; } metric[MAX_METRICS];
    int nmetrics;
} Report;

typedef struct {
    const char *summary;                    /* one line, for --help */
    const Setting *settings;                /* tool settings, key==NULL ends */
    const char *extra_help;                 /* extra --help text, may be NULL */
    int needs_baseline;                     /* rates: sample twice before the first report */
    int (*collect)(void);                   /* take a sample; -1 = failed */
    void (*report)(Report *r);              /* describe the latest sample */
    void (*json)(FILE *f);                  /* extra ,"key":value members */
    int (*option)(int argc, char **argv, int *i);   /* own actions: 1 = taken, 0 = not ours, -1 = error */
    int (*action)(void);                    /* >= 0: exit status, -1 = nothing to do */
    int (*key)(int ch);                     /* TUI key: 1 = resample, 0 = ignored */
    const char *key_help;                   /* footer text for own keys */
} Tool;

static const Tool g_tool;

static Line *r_add(Report *r, int type, int sev)
{
    static Line spare;
    if (r->n == r->cap) {
        int cap = r->cap ? r->cap * 2 : 128;
        Line *v = realloc(r->v, (size_t)cap * sizeof(*v));
        if (!v) return &spare;
        r->v = v;
        r->cap = cap;
    }
    Line *l = &r->v[r->n++];
    memset(l, 0, sizeof(*l));
    l->type = type;
    l->sev = sev;
    return l;
}

#define R_VFMT(l, fmt) do { va_list ap_; va_start(ap_, fmt); \
    vsnprintf((l)->text, sizeof((l)->text), fmt, ap_); va_end(ap_); sanitize((l)->text); } while (0)

PRINTF(2, 3) static void r_title(Report *r, const char *fmt, ...) { Line *l = r_add(r, L_TITLE, 0); R_VFMT(l, fmt); }
PRINTF(2, 3) static void r_text(Report *r, const char *fmt, ...) { Line *l = r_add(r, L_TEXT, 0); R_VFMT(l, fmt); }
PRINTF(3, 4) static void r_sev(Report *r, int sev, const char *fmt, ...) { Line *l = r_add(r, L_TEXT, sev); R_VFMT(l, fmt); }
PRINTF(2, 3) static void r_head(Report *r, const char *fmt, ...) { Line *l = r_add(r, L_HEAD, SEV_DIM); R_VFMT(l, fmt); }

PRINTF(3, 4) static void r_kv(Report *r, const char *label, const char *fmt, ...)
{
    Line *l = r_add(r, L_KV, 0);
    copy_str(l->label, sizeof(l->label), label);
    sanitize(l->label);
    R_VFMT(l, fmt);
}

static int pct_sev(double pct) { return pct < 60 ? SEV_OK : pct < 85 ? SEV_WARN : SEV_CRIT; }

PRINTF(5, 6) static void r_bar(Report *r, const char *label, double pct, int sev, const char *fmt, ...)
{
    Line *l = r_add(r, L_BAR, sev);
    l->pct = !(pct >= 0) ? 0 : pct > 100 ? 100 : pct;
    copy_str(l->label, sizeof(l->label), label);
    sanitize(l->label);
    R_VFMT(l, fmt);
}

static struct { char key[48]; double v[HIST_LEN]; int n, head; unsigned used; } g_hist[MAX_HIST];
static unsigned g_hist_clock = 0;

/* A trend line. max > 0 scales to 0..max, otherwise to the largest
 * sample shown. Histories are kept per key; the least recently used one
 * is recycled when devices come and go. */
PRINTF(6, 7) static void r_spark(Report *r, const char *key, const char *label, double val, double max,
                                 const char *fmt, ...)
{
    int slot = -1, lru = 0;
    for (int i = 0; i < MAX_HIST && slot < 0; i++) {
        if (g_hist[i].n && strcmp(g_hist[i].key, key) == 0) slot = i;
        if (g_hist[i].used < g_hist[lru].used) lru = i;
    }
    if (slot < 0) {
        slot = lru;
        memset(&g_hist[slot], 0, sizeof(g_hist[slot]));
        copy_str(g_hist[slot].key, sizeof(g_hist[slot].key), key);
    }
    g_hist[slot].used = ++g_hist_clock;
    if (r->fresh) {
        g_hist[slot].v[g_hist[slot].head] = val >= 0 ? val : 0;
        g_hist[slot].head = (g_hist[slot].head + 1) % HIST_LEN;
        if (g_hist[slot].n < HIST_LEN) g_hist[slot].n++;
    }
    Line *l = r_add(r, L_SPARK, SEV_DIM);
    copy_str(l->label, sizeof(l->label), label);
    sanitize(l->label);
    int n = g_hist[slot].n, start = (g_hist[slot].head - n + HIST_LEN) % HIST_LEN;
    if (max <= 0)
        for (int i = 0; i < n; i++) max = fmax(max, g_hist[slot].v[(start + i) % HIST_LEN]);
    for (int i = 0; i < n; i++) {
        double v = max > 0 ? g_hist[slot].v[(start + i) % HIST_LEN] / max : 0;
        l->spark[i] = (unsigned char)(v >= 1 ? 7 : v * 7 + 0.5);
    }
    l->nspark = n;
    R_VFMT(l, fmt);
}

/* name must be a string literal; emit the same names in the same order
 * for every sample (NAN = unknown) so CSV columns stay put. */
static void r_metric(Report *r, const char *name, double val)
{
    if (r->nmetrics >= MAX_METRICS) return;
    r->metric[r->nmetrics].name = name;
    r->metric[r->nmetrics++].val = val;
}

/* ---------------------------------------------------------------------
 * Alerts and events. A tool calls r_alert() for every condition that is
 * true in a sample; it's raised once it has held for --alert-duration
 * and cleared by the first sample without it. Events are one-off facts
 * ("USB device connected").
 * ------------------------------------------------------------------- */

typedef struct {
    char key[64], msg[256];
    double since;               /* monotonic; first sample it was seen in */
    int active, seen;
} Alert;

static Alert g_alerts[MAX_ALERTS];
static int g_nalerts = 0;
static struct { time_t ts; char msg[256]; } g_events[MAX_EVENTS];
static int g_nevents = 0, g_new_events = 0;     /* newest g_new_events not yet logged */

PRINTF(3, 4) static void r_alert(Report *r, const char *key, const char *fmt, ...)
{
    if (!r->fresh) return;
    Alert *a = NULL;
    for (int i = 0; i < g_nalerts && !a; i++)
        if (strcmp(g_alerts[i].key, key) == 0) a = &g_alerts[i];
    if (!a) {
        if (g_nalerts == MAX_ALERTS) return;
        a = &g_alerts[g_nalerts++];
        memset(a, 0, sizeof(*a));
        copy_str(a->key, sizeof(a->key), key);
        a->since = mono_now();
    }
    a->seen = 1;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->msg, sizeof(a->msg), fmt, ap);
    va_end(ap);
    sanitize(a->msg);
}

PRINTF(1, 2) static void add_event(const char *fmt, ...)
{
    if (g_nevents == MAX_EVENTS) {
        memmove(&g_events[0], &g_events[1], sizeof(g_events) - sizeof(g_events[0]));
        g_nevents--;
    }
    g_events[g_nevents].ts = time(NULL);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_events[g_nevents].msg, sizeof(g_events[0].msg), fmt, ap);
    va_end(ap);
    sanitize(g_events[g_nevents++].msg);
    if (g_new_events < MAX_EVENTS) g_new_events++;
}

static int active_alerts(void)
{
    int n = 0;
    for (int i = 0; i < g_nalerts; i++) n += g_alerts[i].active;
    return n;
}

static int g_daemon = 0;
static char g_host[256] = "unknown", g_kernel[128] = "unknown";
static void log_note(const char *kind, time_t ts, const char *msg);

static void run_alert_cmd(const char *state, const Alert *a)
{
    if (!g_daemon || !g_cfg.alert_cmd[0]) return;
    pid_t pid = fork();
    if (pid != 0) return;       /* SIGCHLD is ignored in the daemon: no zombies */
    setsid();
    signal(SIGCHLD, SIG_DFL);
    setenv(ENVPREFIX "_ALERT_STATE", state, 1);
    setenv(ENVPREFIX "_ALERT_KEY", a->key, 1);
    setenv(ENVPREFIX "_ALERT_MESSAGE", a->msg, 1);
    setenv(ENVPREFIX "_HOST", g_host, 1);
    int fd = open("/dev/null", O_RDONLY);
    if (fd >= 0) { dup2(fd, STDIN_FILENO); if (fd > 2) close(fd); }
    execl("/bin/sh", "sh", "-c", g_cfg.alert_cmd, (char *)NULL);
    _exit(127);
}

/* Raises/clears alerts after a fresh report. */
static void alerts_update(time_t ts)
{
    double now = mono_now();
    for (int i = 0; i < g_nalerts; i++) {
        Alert *a = &g_alerts[i];
        if (a->seen) {
            a->seen = 0;
            if (a->active || now - a->since < (double)g_cfg.alert_secs) continue;
            a->active = 1;
            if (g_daemon) syslog(LOG_WARNING, "ALERT: %s", a->msg);
            log_note("ALERT", ts, a->msg);
            run_alert_cmd("raised", a);
            continue;
        }
        if (a->active) {
            if (g_daemon) syslog(LOG_NOTICE, "RECOVERED: %s", a->msg);
            log_note("RECOVERED", ts, a->msg);
            run_alert_cmd("cleared", a);
        }
        g_alerts[i--] = g_alerts[--g_nalerts];
    }
    for (int i = g_nevents > g_new_events ? g_nevents - g_new_events : 0; i < g_nevents; i++) {
        if (g_daemon) syslog(LOG_INFO, "%s", g_events[i].msg);
        log_note("EVENT", g_events[i].ts, g_events[i].msg);
    }
    g_new_events = 0;
}

static Report g_rep;

static void build_report(int fresh)
{
    g_rep.n = 0;
    g_rep.nmetrics = 0;
    g_rep.fresh = fresh;
    if (fresh) g_rep.ts = time(NULL);
    g_tool.report(&g_rep);
    if (fresh) alerts_update(g_rep.ts);
    if (g_nevents) {
        r_title(&g_rep, "RECENT EVENTS");
        for (int i = g_nevents - 1; i >= 0; i--) {
            char t[32];
            time_str(g_events[i].ts, "%H:%M:%S", t, sizeof(t));
            r_text(&g_rep, "%s  %s", t, g_events[i].msg);
        }
    }
}

/* Takes the first sample (two, a moment apart, for tools showing rates). */
static int first_sample(void)
{
    if (g_tool.collect() != 0) return -1;
    if (g_tool.needs_baseline) {
        usleep(500000);
        if (g_tool.collect() != 0) return -1;
    }
    return 0;
}

/* ---------------------------------------------------------------------
 * Text rendering (--once, logs, --plain)
 * ------------------------------------------------------------------- */

static int g_utf8 = 0;
static const char *const kSevAnsi[] = { "", "\x1b[32m", "\x1b[33m", "\x1b[1;31m", "\x1b[2m" };

static void spark_str(const Line *l, char *buf, size_t len)
{
    static const char *const blocks[] = { "▁", "▂", "▃", "▄", "▅", "▆", "▇", "█" };
    static const char ascii[] = "_.-:=+*#";
    size_t pos = 0;
    buf[0] = '\0';
    for (int i = 0; i < l->nspark && pos + 4 < len; i++) {
        if (g_utf8) { memcpy(buf + pos, blocks[l->spark[i]], 3); pos += 3; }
        else buf[pos++] = ascii[l->spark[i]];
        buf[pos] = '\0';
    }
}

/* Two short KV lines in a row share one output line. */
static int kv_pair(const Report *r, int i)
{
    return r->v[i].type == L_KV && i + 1 < r->n && r->v[i + 1].type == L_KV &&
           strlen(r->v[i].text) < 22 && strlen(r->v[i + 1].text) < 40;
}

static void render_text(FILE *f, const Report *r, int ansi, int with_trends)
{
    const char *off = ansi ? "\x1b[0m" : "";
    for (int i = 0; i < r->n; i++) {
        const Line *l = &r->v[i];
        const char *on = ansi ? kSevAnsi[l->sev] : "";
        char label[40], spark[HIST_LEN * 3 + 4];
        snprintf(label, sizeof(label), "%s:", l->label);
        switch (l->type) {
        case L_TITLE:
            fprintf(f, "%s%s%s%s\n", i ? "\n" : "", ansi ? "\x1b[1;36m" : "", l->text, off);
            break;
        case L_KV:
            if (kv_pair(r, i)) {
                char label2[40];
                snprintf(label2, sizeof(label2), "%s:", l[1].label);
                fprintf(f, "  %-18s%-24s%-18s%s\n", label, l->text, label2, l[1].text);
                i++;
            } else {
                fprintf(f, "  %-18s%s\n", label, l->text);
            }
            break;
        case L_BAR: {
            int filled = (int)(l->pct / 100 * 30 + 0.5);
            fprintf(f, "  %-18.18s[%s", l->label, on);
            for (int k = 0; k < 30; k++) fputc(k < filled ? '#' : '-', f);
            fprintf(f, "%s] %5.1f%%  %s\n", off, l->pct, l->text);
            break;
        }
        case L_SPARK:
            if (!with_trends) break;
            spark_str(l, spark, sizeof(spark));
            fprintf(f, "  %-18.18s%s%s%s  %s\n", l->label, on, spark, off, l->text);
            break;
        default:
            fprintf(f, "  %s%s%s\n", on, l->text, off);
        }
    }
}

/* ---------------------------------------------------------------------
 * JSON / CSV
 * ------------------------------------------------------------------- */

static void json_str(FILE *f, const char *s)
{
    fputc('"', f);
    for (const unsigned char *p = (const unsigned char *)s; *p;) {
        int n = utf8_len(p);
        if (n == 0) { fputc('?', f); p++; continue; }
        if (*p == '"' || *p == '\\') fprintf(f, "\\%c", *p);
        else if (*p < 0x20 || *p == 0x7f) fprintf(f, "\\u%04x", *p);
        else fwrite(p, 1, (size_t)n, f);
        p += n;
    }
    fputc('"', f);
}

static void put_num(FILE *f, double v)
{
    if (v == floor(v) && fabs(v) < 1e18) fprintf(f, "%.0f", v);
    else fprintf(f, "%.3f", v);
}

/* ,"key":value - the comma is left out right after '{' (first != 0) */
static void j_num(FILE *f, int first, const char *key, double v)
{
    fprintf(f, "%s\"%s\":", first ? "" : ",", key);
    if (isfinite(v)) put_num(f, v);
    else fputs("null", f);
}

static void j_str(FILE *f, int first, const char *key, const char *v)
{
    fprintf(f, "%s\"%s\":", first ? "" : ",", key);
    if (v) json_str(f, v);
    else fputs("null", f);
}

static void write_json(FILE *f, const Report *r)
{
    char iso[40];
    time_str(r->ts, "%Y-%m-%dT%H:%M:%S%z", iso, sizeof(iso));
    fprintf(f, "{\"ts\":%lld", (long long)r->ts);
    j_str(f, 0, "time", iso);
    j_str(f, 0, "host", g_host);
    j_str(f, 0, "kernel", g_kernel);
    j_str(f, 0, "version", VERSION);
    fputs(",\"metrics\":{", f);
    for (int i = 0; i < r->nmetrics; i++) j_num(f, i == 0, r->metric[i].name, r->metric[i].val);
    fputs("},\"alerts\":[", f);
    int first = 1;
    for (int i = 0; i < g_nalerts; i++) {
        if (!g_alerts[i].active) continue;
        if (!first) fputc(',', f);
        first = 0;
        json_str(f, g_alerts[i].msg);
    }
    fputc(']', f);
    if (g_tool.json) g_tool.json(f);
    fputs("}\n", f);
}

static void csv_header(const Report *r, char *buf, size_t len)
{
    size_t n = (size_t)snprintf(buf, len, "ts,time,host");
    for (int i = 0; i < r->nmetrics && n < len; i++)
        n += (size_t)snprintf(buf + n, len - n, ",%s", r->metric[i].name);
    if (n < len) snprintf(buf + n, len - n, ",alerts");
}

static void write_csv(FILE *f, const Report *r)
{
    char iso[40];
    time_str(r->ts, "%Y-%m-%dT%H:%M:%S%z", iso, sizeof(iso));
    fprintf(f, "%lld,%s,", (long long)r->ts, iso);
    for (const char *p = g_host; *p; p++) fputc(strchr(",\"\n\r", *p) ? '_' : *p, f);
    for (int i = 0; i < r->nmetrics; i++) {
        fputc(',', f);
        if (isfinite(r->metric[i].val)) put_num(f, r->metric[i].val);
    }
    fprintf(f, ",%d\n", active_alerts());
}

static void write_text(FILE *f, const Report *r)
{
    static const char bar[] = "======================================================================";
    char ts[64];
    time_str(r->ts, "%Y-%m-%d %H:%M:%S %Z", ts, sizeof(ts));
    fprintf(f, "%s\n%s   host=%s   kernel=%s\n%s\n", bar, ts, g_host, g_kernel, bar);
    render_text(f, r, 0, 0);
    fputc('\n', f);
}

/* ---------------------------------------------------------------------
 * Log files: one per calendar day, YYYY-MM-DD.{log,jsonl,csv}[.gz]
 * ------------------------------------------------------------------- */

static const char *const kLogExt[] = { "log", "jsonl", "csv" };
static FILE *g_log = NULL;
static char g_log_day[16] = "", g_logdir[1024] = "", g_log_err[256] = "";
static int g_logging = 0;

static void log_error(const char *what, const char *path)
{
    char msg[sizeof(g_log_err)];
    snprintf(msg, sizeof(msg), "%s '%.150s': %s", what, path, strerror(errno));
    if (strcmp(msg, g_log_err) == 0) return;    /* don't repeat it every interval */
    copy_str(g_log_err, sizeof(g_log_err), msg);
    fprintf(stderr, "%s: %s\n", PROGNAME, msg);
}

static int mkdir_p(const char *path)
{
    char tmp[1024];
    copy_str(tmp, sizeof(tmp), path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    struct stat st;
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    if (stat(tmp, &st) != 0) return -1;
    if (!S_ISDIR(st.st_mode)) { errno = ENOTDIR; return -1; }
    return 0;
}

/* When root writes into the service user's log dir, hand it the file so
 * the daemon can keep appending. */
static void match_dir_owner(int fd)
{
    struct stat st;
    if (geteuid() == 0 && stat(g_logdir, &st) == 0 && st.st_uid != 0 &&
        fchown(fd, st.st_uid, st.st_gid) != 0)
        log_error("cannot change owner of files in", g_logdir);
}

/* Recognises only the names we write ourselves, so other files in the
 * directory are never deleted or compressed. */
static int log_name_parse(const char *name, struct tm *tm, int *fmt, int *gz)
{
    for (int i = 0; i < 10; i++)
        if (i == 4 || i == 7 ? name[i] != '-' : !isdigit((unsigned char)name[i])) return -1;
    if (name[10] != '.') return -1;
    for (int i = 0; i < 3; i++) {
        size_t n = strlen(kLogExt[i]);
        if (strncmp(name + 11, kLogExt[i], n) != 0) continue;
        const char *rest = name + 11 + n;
        if (*rest && strcmp(rest, ".gz") != 0) continue;
        memset(tm, 0, sizeof(*tm));
        tm->tm_year = atoi(name) - 1900;
        tm->tm_mon = atoi(name + 5) - 1;
        tm->tm_mday = atoi(name + 8);
        tm->tm_hour = 12;                       /* noon: clear of DST changes */
        tm->tm_isdst = -1;
        if (tm->tm_mon < 0 || tm->tm_mon > 11 || tm->tm_mday < 1 || tm->tm_mday > 31) return -1;
        *fmt = i;
        *gz = *rest != '\0';
        return 0;
    }
    return -1;
}

static int log_age_days(struct tm *file_tm, time_t now)
{
    struct tm today;
    localtime_r(&now, &today);
    today.tm_hour = 12; today.tm_min = today.tm_sec = 0; today.tm_isdst = -1;
    return (int)lround(difftime(mktime(&today), mktime(file_tm)) / 86400.0);
}

static int gzip_file(const char *src)
{
    char dst[PATH_MAX], tmp[PATH_MAX];
    snprintf(dst, sizeof(dst), "%s.gz", src);
    snprintf(tmp, sizeof(tmp), "%s.gz.tmp", src);
    int append = access(dst, F_OK) == 0;        /* add a gzip member to it */
    FILE *in = fopen(src, "rbe");
    if (!in) return -1;
    gzFile out = gzopen(append ? dst : tmp, append ? "abe9" : "wbe9");
    if (!out) { fclose(in); return -1; }
    char buf[65536];
    size_t n;
    int ok = 1;
    while (ok && (n = fread(buf, 1, sizeof(buf), in)) > 0) ok = gzwrite(out, buf, (unsigned)n) == (int)n;
    if (ferror(in)) ok = 0;
    fclose(in);
    if (gzclose(out) != Z_OK) ok = 0;
    if (ok && !append && rename(tmp, dst) != 0) ok = 0;
    if (!ok) { if (!append) unlink(tmp); return -1; }
    int fd = open(dst, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { match_dir_owner(fd); close(fd); }
    return unlink(src);
}

static void logs_maintain(void)
{
    if (g_cfg.retention_days <= 0 && g_cfg.compress_days <= 0) return;
    DIR *dir = opendir(g_logdir);
    if (!dir) return;
    struct dirent *e;
    while ((e = readdir(dir)) != NULL) {
        struct tm tm;
        int fmt, gz;
        char path[PATH_MAX];
        if (log_name_parse(e->d_name, &tm, &fmt, &gz) != 0) continue;
        int age = log_age_days(&tm, time(NULL));
        snprintf(path, sizeof(path), "%s/%s", g_logdir, e->d_name);
        if (g_cfg.retention_days > 0 && age > g_cfg.retention_days) {
            if (unlink(path) != 0) log_error("cannot delete expired log", path);
        } else if (g_cfg.compress_days > 0 && !gz && age >= g_cfg.compress_days) {
            if (gzip_file(path) != 0) log_error("cannot compress log", path);
        }
    }
    closedir(dir);
}

static void log_close(void)
{
    if (g_log) fclose(g_log);
    g_log = NULL;
    g_log_day[0] = '\0';
}

static int log_open(void)
{
    char day[16], path[PATH_MAX];
    time_str(time(NULL), "%Y-%m-%d", day, sizeof(day));
    if (g_log && strcmp(day, g_log_day) == 0) return 0;
    log_close();
    snprintf(path, sizeof(path), "%s/%s.%s", g_logdir, day, kLogExt[g_cfg.format]);
    g_log = fopen(path, "a+e");
    if (!g_log) { log_error("cannot open log file", path); return -1; }
    match_dir_owner(fileno(g_log));
    copy_str(g_log_day, sizeof(g_log_day), day);
    if (g_cfg.format == FMT_CSV) {              /* header once per set of columns */
        static char have[8192], want[8192], line[8192];
        have[0] = '\0';
        while (fgets(line, sizeof(line), g_log))
            if (strncmp(line, "ts,", 3) == 0) copy_str(have, sizeof(have), line);
        have[strcspn(have, "\n")] = '\0';
        csv_header(&g_rep, want, sizeof(want));
        fseek(g_log, 0, SEEK_END);
        if (strcmp(have, want) != 0) fprintf(g_log, "%s\n", want);
    }
    logs_maintain();                            /* a new day: a cheap time to tidy up */
    return 0;
}

static void log_flush(void)
{
    if (fflush(g_log) != 0) { log_error("cannot write log in", g_logdir); clearerr(g_log); }
    else g_log_err[0] = '\0';
}

/* Alert and event lines in the log file. CSV has no room for them; its
 * "alerts" column carries the number of active alerts. */
static void log_note(const char *kind, time_t ts, const char *msg)
{
    if (!g_logging || !(g_cfg.target & TARGET_FILE) || g_cfg.format == FMT_CSV || log_open() != 0) return;
    char t[64];
    if (g_cfg.format == FMT_JSON) {
        char low[16];
        copy_str(low, sizeof(low), kind);
        for (char *p = low; *p; p++) *p = (char)tolower((unsigned char)*p);
        time_str(ts, "%Y-%m-%dT%H:%M:%S%z", t, sizeof(t));
        fprintf(g_log, "{\"ts\":%lld", (long long)ts);
        j_str(g_log, 0, "time", t);
        j_str(g_log, 0, "host", g_host);
        j_str(g_log, 0, "event", low);
        j_str(g_log, 0, "message", msg);
        fputs("}\n", g_log);
    } else {
        time_str(ts, "%Y-%m-%d %H:%M:%S", t, sizeof(t));
        fprintf(g_log, "!!! %s %s: %s\n\n", kind, t, msg);
    }
    log_flush();
}

/* systemd journal native protocol (one datagram of KEY=value lines), so
 * there's no libsystemd dependency. */
static void journal_emit(const Report *r)
{
    static int warned = 0;
    char *buf = NULL;
    size_t len = 0;
    FILE *m = open_memstream(&buf, &len);
    if (!m) return;
    fprintf(m, "MESSAGE=");
    for (int i = 0, shown = 0; i < r->nmetrics && shown < 8; i++) {
        if (!isfinite(r->metric[i].val)) continue;
        fprintf(m, "%s%s=", shown++ ? " " : "", r->metric[i].name);
        put_num(m, r->metric[i].val);
    }
    fprintf(m, "\nPRIORITY=6\nSYSLOG_IDENTIFIER=" PROGNAME "\n");
    for (int i = 0; i < r->nmetrics; i++) {
        if (!isfinite(r->metric[i].val)) continue;
        fprintf(m, ENVPREFIX "_");
        for (const char *p = r->metric[i].name; *p; p++) fputc(toupper((unsigned char)*p), m);
        fputc('=', m);
        put_num(m, r->metric[i].val);
        fputc('\n', m);
    }
    fprintf(m, ENVPREFIX "_JSON=");
    write_json(m, r);                           /* ends with '\n' */
    fclose(m);

    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    copy_str(sa.sun_path, sizeof(sa.sun_path), JOURNAL_SOCKET);
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    ssize_t n = fd < 0 ? -1 : sendto(fd, buf, len, MSG_NOSIGNAL, (struct sockaddr *)&sa, sizeof(sa));
    if (n != (ssize_t)len) {
        if (!warned) fprintf(stderr, "%s: systemd journal unavailable (%s), using stderr\n", PROGNAME, strerror(errno));
        warned = 1;
        fprintf(stderr, "%.*s\n", (int)strcspn(buf, "\n") - 8, buf + 8);
    }
    if (fd >= 0) close(fd);
    free(buf);
}

static void log_sample(const Report *r)
{
    if (g_cfg.target & TARGET_JOURNAL) journal_emit(r);
    if (!(g_cfg.target & TARGET_FILE) || log_open() != 0) return;
    if (g_cfg.format == FMT_JSON) write_json(g_log, r);
    else if (g_cfg.format == FMT_CSV) write_csv(g_log, r);
    else write_text(g_log, r);
    log_flush();
}

/* ---------------------------------------------------------------------
 * Parsing values
 * ------------------------------------------------------------------- */

/* "5", "5s", "5m", "1h", "2d" -> seconds, or -1 */
static long parse_interval(const char *s)
{
    char *end;
    double v = strtod(s, &end);
    if (end == s || !isfinite(v) || v < 0) return -1;
    static const char suffix[] = "smhd";
    static const long mult[] = { 1, 60, 3600, 86400 };
    if (*end) {
        const char *p = strchr(suffix, tolower((unsigned char)*end));
        if (!p || end[1]) return -1;
        v *= (double)mult[p - suffix];
    }
    return v > (double)MAX_INTERVAL ? -1 : (long)v;
}

/* "500", "10K", "1.5M", "2G" -> bytes (powers of 1024), or -1 */
static double parse_size(const char *s)
{
    char *end;
    double v = strtod(s, &end);
    if (end == s || !isfinite(v) || v < 0) return -1;
    static const char suffix[] = "KMGT";
    if (*end) {
        const char *p = strchr(suffix, toupper((unsigned char)*end));
        if (!p) return -1;
        v *= pow(1024, (double)(p - suffix + 1));
        end++;
        if (*end == 'i') end++;
        if (*end == 'B' || *end == 'b') end++;
        if (*end) return -1;
    }
    return v;
}

static int parse_when(const char *s, time_t now, int is_end, time_t *out)
{
    static const char *const fmts[] = { "%Y-%m-%d %H:%M:%S", "%Y-%m-%dT%H:%M:%S", "%Y-%m-%d %H:%M",
                                        "%Y-%m-%dT%H:%M", "%Y-%m-%d", NULL };
    struct tm tm;
    int whole_day = 0;
    if (strcmp(s, "now") == 0) { *out = now; return 0; }
    if (strcmp(s, "today") == 0 || strcmp(s, "yesterday") == 0) {
        localtime_r(&now, &tm);
        tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
        if (*s == 'y') tm.tm_mday--;
        whole_day = 1;
    } else {
        int i = 0;
        for (; fmts[i]; i++) {
            memset(&tm, 0, sizeof(tm));
            const char *end = strptime(s, fmts[i], &tm);
            if (end && !*end) break;
        }
        if (!fmts[i]) {
            long secs = parse_interval(s);
            if (secs < 0) return -1;
            *out = now - secs;
            return 0;
        }
        whole_day = fmts[i + 1] == NULL;
    }
    if (whole_day && is_end) { tm.tm_hour = 23; tm.tm_min = 59; tm.tm_sec = 59; }
    tm.tm_isdst = -1;
    *out = mktime(&tm);
    return 0;
}

static int set_value(const Setting *s, const char *v, char *err, size_t errlen)
{
    char *end;
    double d;
    switch (s->type) {
    case ST_INTERVAL: case ST_DURATION: {
        long n = parse_interval(v);
        if (n < 0) { snprintf(err, errlen, "invalid interval '%s' (use 5s, 5m, 1h or 1d)", v); return -1; }
        *(long *)s->ptr = s->type == ST_INTERVAL && n < 1 ? 1 : n;
        return 0;
    }
    case ST_INT: case ST_NUM:
        d = strtod(v, &end);
        if (s->type == ST_NUM && *end == '%') end++;
        if (end == v || *end || !(d >= s->min && d <= s->max) || (s->type == ST_INT && d != floor(d))) {
            snprintf(err, errlen, "invalid value '%s' (expected %g to %g)", v, s->min, s->max);
            return -1;
        }
        if (s->type == ST_INT) *(int *)s->ptr = (int)d;
        else *(double *)s->ptr = d;
        return 0;
    case ST_SIZE:
        d = parse_size(v);
        if (d < 0) { snprintf(err, errlen, "invalid size '%s' (use 500K, 10M, 1G)", v); return -1; }
        *(double *)s->ptr = d;
        return 0;
    case ST_BOOL:
        if (!strcasecmp(v, "1") || !strcasecmp(v, "yes") || !strcasecmp(v, "true") || !strcasecmp(v, "on")) *(int *)s->ptr = 1;
        else if (!strcasecmp(v, "0") || !strcasecmp(v, "no") || !strcasecmp(v, "false") || !strcasecmp(v, "off")) *(int *)s->ptr = 0;
        else { snprintf(err, errlen, "invalid yes/no value '%s'", v); return -1; }
        return 0;
    case ST_STR:
        if (strlen(v) >= (size_t)s->max) { snprintf(err, errlen, "value too long"); return -1; }
        copy_str(s->ptr, (size_t)s->max, v);
        return 0;
    case ST_FORMAT:
        for (int i = 0; i < 3; i++) {
            static const char *const names[] = { "text", "json", "csv" };
            if (!strcasecmp(v, names[i])) { *(int *)s->ptr = i; return 0; }
        }
        snprintf(err, errlen, "invalid format '%s' (use text, json or csv)", v);
        return -1;
    case ST_TARGET:
        if (!strcasecmp(v, "file")) *(int *)s->ptr = TARGET_FILE;
        else if (!strcasecmp(v, "journal")) *(int *)s->ptr = TARGET_JOURNAL;
        else if (!strcasecmp(v, "both")) *(int *)s->ptr = TARGET_FILE | TARGET_JOURNAL;
        else { snprintf(err, errlen, "invalid log target '%s' (use file, journal or both)", v); return -1; }
        return 0;
    }
    return -1;
}

static const Setting *setting_at(int i)
{
    int ncore = (int)(sizeof(kCoreSettings) / sizeof(kCoreSettings[0])) - 1;
    if (i < ncore) return &kCoreSettings[i];
    const Setting *s = g_tool.settings ? &g_tool.settings[i - ncore] : NULL;
    return s && s->key ? s : NULL;
}

/* Bad lines are reported and skipped: a typo in the config must not stop
 * the service. Returns -1 only if the file can't be opened. */
static int config_load(const char *path)
{
    FILE *f = fopen(path, "re");
    if (!f) return -1;
    char line[2048], err[256];
    for (int no = 1; fgets(line, sizeof(line), f); no++) {
        char *key = trim(line);
        if (!*key || *key == '#') continue;
        if (strncmp(key, "export ", 7) == 0) key = trim(key + 7);
        char *eq = strchr(key, '=');
        if (!eq) { fprintf(stderr, "%s: %s:%d: expected KEY=VALUE, ignoring\n", PROGNAME, path, no); continue; }
        *eq = '\0';
        key = trim(key);
        char *val = trim(eq + 1);
        size_t n = strlen(val);
        if (n >= 2 && (*val == '"' || *val == '\'') && val[n - 1] == *val) { val[n - 1] = '\0'; val++; }
        const Setting *s = NULL;
        if (strncmp(key, ENVPREFIX "_", sizeof(ENVPREFIX)) == 0)
            for (int i = 0; (s = setting_at(i)) != NULL; i++)
                if (strcmp(key + sizeof(ENVPREFIX), s->key) == 0) break;
        if (!s) fprintf(stderr, "%s: %s:%d: unknown setting '%s', ignoring\n", PROGNAME, path, no, key);
        else if (set_value(s, val, err, sizeof(err)) != 0)
            fprintf(stderr, "%s: %s:%d: %s, ignoring\n", PROGNAME, path, no, err);
    }
    fclose(f);
    return 0;
}

static void env_load(void)
{
    const Setting *s;
    for (int i = 0; (s = setting_at(i)) != NULL; i++) {
        char name[96], err[256];
        snprintf(name, sizeof(name), ENVPREFIX "_%s", s->key);
        const char *v = getenv(name);
        if (v && *v && set_value(s, v, err, sizeof(err)) != 0)
            fprintf(stderr, "%s: $%s: %s, ignoring\n", PROGNAME, name, err);
    }
}

/* ---------------------------------------------------------------------
 * --replay: print logged snapshots back out, filtered by time
 * ------------------------------------------------------------------- */

static int header_time(const char *line, time_t *out)
{
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    if (!strptime(line, "%Y-%m-%d %H:%M:%S", &tm)) return -1;
    tm.tm_isdst = -1;
    *out = mktime(&tm);
    return 0;
}

static int replay_file(const char *path, int fmt, time_t since, time_t until)
{
    static char last_header[8192];
    gzFile g = gzopen(path, "rbe");             /* reads plain files too */
    if (!g) { fprintf(stderr, "%s: cannot read '%s': %s\n", PROGNAME, path, strerror(errno)); return 0; }
    size_t cap = 1 << 20;
    char *line = malloc(cap), held[8192] = "";
    int include = 0, printed = 0, after_ts = 0, tail = 0;
    while (line && gzgets(g, line, (int)cap)) {
        time_t t = 0;
        int partial = strchr(line, '\n') == NULL;
        if (tail) {                             /* rest of an over-long line */
            if (include) fputs(line, stdout);
        } else if (fmt == FMT_JSON) {
            t = strncmp(line, "{\"ts\":", 6) == 0 ? (time_t)atoll(line + 6) : -1;
            include = t >= since && t <= until;
            if (include) { fputs(line, stdout); printed++; }
        } else if (fmt == FMT_CSV) {
            if (strncmp(line, "ts,", 3) == 0) { copy_str(held, sizeof(held), line); include = 0; }
            else {
                t = (time_t)atoll(line);
                include = t >= since && t <= until;
                if (include) {
                    if (strcmp(held, last_header) != 0) fputs(held, stdout);
                    copy_str(last_header, sizeof(last_header), held);
                    fputs(line, stdout);
                    printed++;
                }
            }
        } else if (strncmp(line, "=====", 5) == 0 && !after_ts) {
            copy_str(held, sizeof(held), line); /* wait for the timestamp below it */
        } else if (held[0]) {
            after_ts = header_time(line, &t) == 0;
            if (after_ts) { include = t >= since && t <= until; printed += include; }
            if (include) { fputs(held, stdout); fputs(line, stdout); }
            held[0] = '\0';
        } else {
            const char *sp = strncmp(line, "!!! ", 4) == 0 ? strchr(line + 4, ' ') : NULL;
            int show = include;
            after_ts = 0;
            if (sp && header_time(sp + 1, &t) == 0) {
                show = t >= since && t <= until;
                printed += show;
            }
            if (show) fputs(line, stdout);
        }
        tail = partial;
    }
    free(line);
    gzclose(g);
    return printed;
}

static int name_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static int run_replay(time_t since, time_t until)
{
    DIR *dir = opendir(g_logdir);
    if (!dir) { fprintf(stderr, "%s: cannot open log dir '%s': %s\n", PROGNAME, g_logdir, strerror(errno)); return 1; }
    char lo[16], hi[16];
    time_str(since, "%Y-%m-%d", lo, sizeof(lo));
    time_str(until, "%Y-%m-%d", hi, sizeof(hi));
    char **names = NULL;
    size_t n = 0;
    struct dirent *e;
    struct tm tm;
    int fmt, gz, printed = 0;
    while ((e = readdir(dir)) != NULL) {
        if (log_name_parse(e->d_name, &tm, &fmt, &gz) != 0 ||
            strncmp(e->d_name, lo, 10) < 0 || strncmp(e->d_name, hi, 10) > 0) continue;
        char **v = realloc(names, (n + 1) * sizeof(*names));
        if (!v || !(v[n] = strdup(e->d_name))) { names = v ? v : names; break; }
        names = v;
        n++;
    }
    closedir(dir);
    if (n) qsort(names, n, sizeof(*names), name_cmp);
    for (size_t i = 0; i < n; i++) {
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s/%s", g_logdir, names[i]);
        log_name_parse(names[i], &tm, &fmt, &gz);
        printed += replay_file(path, fmt, since, until);
        free(names[i]);
    }
    free(names);
    if (printed) return 0;
    fprintf(stderr, "%s: no logged snapshots in '%s' for that time range\n", PROGNAME, g_logdir);
    return 1;
}

/* ---------------------------------------------------------------------
 * Loops
 * ------------------------------------------------------------------- */

static volatile sig_atomic_t g_stop = 0, g_reload = 0;
static void on_stop(int sig) { (void)sig; g_stop = 1; }
static void on_reload(int sig) { (void)sig; g_reload = 1; }

static void on_signal(int sig, void (*fn)(int))
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = fn;                         /* no SA_RESTART: wake sleeps */
    sigaction(sig, &sa, NULL);
}

/* The next wall-clock multiple of the interval (:00, :05, :10 ... for
 * 5m), so samples neither drift nor depend on when we started. */
static time_t next_due(time_t now, long interval)
{
    if (86400 % interval != 0) return now + interval;
    struct tm tm;
    localtime_r(&now, &tm);
    tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
    tm.tm_isdst = -1;
    time_t midnight = mktime(&tm);
    if (midnight == (time_t)-1 || midnight > now) return now + interval;
    return midnight + ((now - midnight) / interval + 1) * interval;
}

/* Waits for the next slot. False if asked to stop or reload instead. */
static int wait_next(void)
{
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    time_t due = next_due(now.tv_sec, g_cfg.interval);
    while (!g_stop && !g_reload) {
        clock_gettime(CLOCK_REALTIME, &now);
        double left = (double)(due - now.tv_sec) - (double)now.tv_nsec / 1e9;
        if (left <= 0) return 1;
        if (left > (double)g_cfg.interval) return 1;    /* the clock was set back */
        if (left > 1) left = 1;                 /* signals can land before the sleep */
        struct timespec ts = { (time_t)left, (long)((left - floor(left)) * 1e9) };
        nanosleep(&ts, NULL);
    }
    return 0;
}

static int collect_failed(void)
{
    fprintf(stderr, "%s: cannot read system data: %s\n", PROGNAME, strerror(errno));
    return 1;
}

static int run_once(void)
{
    if (first_sample() != 0) return collect_failed();
    long hold = g_cfg.alert_secs;
    g_cfg.alert_secs = 0;                       /* one sample: show what's true now */
    build_report(1);
    g_cfg.alert_secs = hold;
    if (g_cfg.format == FMT_JSON) write_json(stdout, &g_rep);
    else if (g_cfg.format == FMT_CSV) {
        static char h[8192];
        csv_header(&g_rep, h, sizeof(h));
        printf("%s\n", h);
        write_csv(stdout, &g_rep);
    } else {
        char ts[64];
        time_str(g_rep.ts, "%Y-%m-%d %H:%M:%S", ts, sizeof(ts));
        printf("%s(1)   %s   host: %s   kernel: %s   %s\n\n", PROGNAME, TOOL_TITLE, g_host, g_kernel, ts);
        for (int i = 0; i < g_nalerts; i++) printf("ALERT: %s\n%s", g_alerts[i].msg, i == g_nalerts - 1 ? "\n" : "");
        render_text(stdout, &g_rep, 0, 0);
    }
    return fflush(stdout) == 0 && !ferror(stdout) ? 0 : 1;
}

static int run_plain(void)
{
    on_signal(SIGINT, on_stop);
    on_signal(SIGTERM, on_stop);
    if (first_sample() != 0) return collect_failed();
    char iv[32], ts[64];
    format_interval(g_cfg.interval, iv, sizeof(iv));
    do {
        build_report(1);
        time_str(g_rep.ts, "%Y-%m-%d %H:%M:%S", ts, sizeof(ts));
        printf("\x1b[H\x1b[2J\x1b[1;7m %s \x1b[0m  %s - %s   refresh: %s   %s\n\n", PROGNAME, TOOL_TITLE, g_host, iv, ts);
        for (int i = 0; i < g_nalerts; i++)
            if (g_alerts[i].active) printf("\x1b[1;41;37m ALERT \x1b[0m %s\n\n", g_alerts[i].msg);
        render_text(stdout, &g_rep, 1, 1);
        printf("\n(Ctrl-C to quit)\n");
        if (fflush(stdout) != 0) break;
    } while (wait_next() && g_tool.collect() == 0);
    printf("\n");
    return 0;
}

static int run_daemon(char **argv)
{
    g_daemon = g_logging = 1;
    on_signal(SIGTERM, on_stop);
    on_signal(SIGINT, on_stop);
    on_signal(SIGHUP, on_reload);
    signal(SIGCHLD, SIG_IGN);
    openlog(PROGNAME, LOG_PID, LOG_DAEMON);
    char iv[32];
    format_interval(g_cfg.interval, iv, sizeof(iv));
    fprintf(stderr, "%s %s: logging every %s to %s\n", PROGNAME, VERSION, iv,
            g_cfg.target == TARGET_JOURNAL ? "the journal" : g_logdir);
    if ((g_cfg.target & TARGET_FILE) && mkdir_p(g_logdir) != 0) log_error("cannot create log dir", g_logdir);

    /* Alerts that were active before a reload stay active, silently. */
    char *carried = getenv(ENVPREFIX "_RELOADED_ALERTS");
    for (char *k = carried ? strtok(carried, "\n") : NULL; k && g_nalerts < MAX_ALERTS; k = strtok(NULL, "\n")) {
        copy_str(g_alerts[g_nalerts].key, sizeof(g_alerts[0].key), k);
        copy_str(g_alerts[g_nalerts].msg, sizeof(g_alerts[0].msg), k);
        g_alerts[g_nalerts++].active = 1;
    }
    unsetenv(ENVPREFIX "_RELOADED_ALERTS");

    int ok = first_sample() == 0;
    do {
        if (ok) { build_report(1); log_sample(&g_rep); }
        else collect_failed();
        if (!wait_next()) break;
        ok = g_tool.collect() == 0;
    } while (1);
    log_close();
    if (g_reload && !g_stop) {
        /* systemctl reload: start over so every setting is re-read */
        char keys[MAX_ALERTS * 65] = "";
        for (int i = 0; i < g_nalerts; i++)
            if (g_alerts[i].active) { strcat(keys, g_alerts[i].key); strcat(keys, "\n"); }
        if (keys[0]) setenv(ENVPREFIX "_RELOADED_ALERTS", keys, 1);
        fprintf(stderr, "%s: reloading configuration\n", PROGNAME);
        execv("/proc/self/exe", argv);
        fprintf(stderr, "%s: reload failed: %s\n", PROGNAME, strerror(errno));
        return 1;
    }
    fprintf(stderr, "%s: stopping\n", PROGNAME);
    return 0;
}

/* ---------------------------------------------------------------------
 * Interactive display
 * ------------------------------------------------------------------- */

#ifdef USE_NCURSES
enum { CP_OK = 1, CP_WARN, CP_CRIT, CP_DIM, CP_HEADER, CP_TITLE, CP_ALERT };
#define PAD_COLS 360

static int sev_attr(int sev)
{
    static const int cp[] = { 0, CP_OK, CP_WARN, CP_CRIT, CP_DIM };
    return sev ? COLOR_PAIR(cp[sev]) | (sev == SEV_DIM ? 0 : A_BOLD) : 0;
}

static void put_attr(WINDOW *w, int attr, const char *s)
{
    wattron(w, attr);
    waddstr(w, s);
    wattroff(w, attr);
}

static WINDOW *tui_pad(const Report *r, int *height)
{
    WINDOW *w = newpad(r->n * 2 + MAX_ALERTS + 8, PAD_COLS);
    if (!w) return NULL;
    char ts[64], buf[512], spark[HIST_LEN * 3 + 4];
    int y = 1;
    time_str(r->ts, "%Y-%m-%d %H:%M:%S", ts, sizeof(ts));
    snprintf(buf, sizeof(buf), "host: %s   kernel: %s   sampled: %s", g_host, g_kernel, ts);
    wmove(w, y, 0);
    put_attr(w, COLOR_PAIR(CP_DIM), buf);
    y += 2;
    for (int i = 0; i < g_nalerts; i++) {
        if (!g_alerts[i].active) continue;
        snprintf(buf, sizeof(buf), " ALERT: %s ", g_alerts[i].msg);
        wmove(w, y++, 0);
        put_attr(w, COLOR_PAIR(CP_ALERT) | A_BOLD, buf);
    }
    if (active_alerts()) y++;
    for (int i = 0; i < r->n; i++) {
        const Line *l = &r->v[i];
        if (l->type == L_TITLE && i) y++;
        wmove(w, y++, l->type == L_TITLE ? 0 : 4);
        switch (l->type) {
        case L_TITLE:
            put_attr(w, COLOR_PAIR(CP_TITLE) | A_BOLD | A_UNDERLINE, l->text);
            break;
        case L_KV:
            wprintw(w, "%-16s", l->label);
            put_attr(w, A_BOLD, l->text);
            if (kv_pair(r, i)) {
                i++;
                wmove(w, y - 1, 46);
                wprintw(w, "%-16s", l[1].label);
                put_attr(w, A_BOLD, l[1].text);
            }
            break;
        case L_BAR: {
            int filled = (int)(l->pct / 100 * 30 + 0.5);
            wprintw(w, "%-18.18s[", l->label);
            wattron(w, sev_attr(l->sev));
            for (int k = 0; k < 30; k++) waddch(w, k < filled ? ACS_CKBOARD : ' ');
            wattroff(w, sev_attr(l->sev));
            waddch(w, ']');
            snprintf(buf, sizeof(buf), " %5.1f%%", l->pct);
            put_attr(w, sev_attr(l->sev), buf);
            wprintw(w, "  %s", l->text);
            break;
        }
        case L_SPARK:
            spark_str(l, spark, sizeof(spark));
            wprintw(w, "%-18.18s", l->label);
            put_attr(w, COLOR_PAIR(CP_TITLE), spark);
            wprintw(w, "  %s", l->text);
            break;
        default:
            put_attr(w, sev_attr(l->sev), l->text);
        }
    }
    *height = y;
    return w;
}

/* A one-line prompt in the footer. Returns 0 if something was typed. */
static int tui_prompt(const char *label, char *buf, int len)
{
    mvhline(LINES - 1, 0, ' ', COLS);
    mvprintw(LINES - 1, 0, "%s", label);
    echo();
    curs_set(1);
    timeout(-1);
    buf[0] = '\0';
    int rc = getnstr(buf, len - 1);
    noecho();
    curs_set(0);
    timeout(200);
    char *t = trim(buf);
    memmove(buf, t, strlen(t) + 1);
    return rc == OK && buf[0] ? 0 : -1;
}

/* Shows text in a box until a key is pressed; returns the key. */
static int tui_popup(const char *text)
{
    int h = 0, w = 30;
    for (const char *p = text; *p; h++) {
        int n = (int)strcspn(p, "\n");
        if (n > w) w = n;
        p += n;
        if (*p) p++;
    }
    if (h > LINES - 2) h = LINES - 2;
    if (w > COLS - 4) w = COLS - 4;
    WINDOW *win = newwin(h + 2, w + 4, (LINES - h - 2) / 2, (COLS - w - 4) / 2);
    if (!win) return ERR;
    box(win, 0, 0);
    for (int i = 0; i < h && *text; i++) {
        int n = (int)strcspn(text, "\n");
        mvwaddnstr(win, i + 1, 2, text, n < w ? n : w);
        text += n;
        if (*text) text++;
    }
    /* A popup right after another one: wipe the first. (getch() would do
     * that too late, on top of this one; hence wgetch(win) below.) */
    if (is_wintouched(stdscr)) wnoutrefresh(stdscr);
    wnoutrefresh(win);
    doupdate();
    int ch = wgetch(win);                       /* waits: no timeout is set on win */
    delwin(win);
    touchwin(stdscr);
    return ch;
}

static int pad_search(WINDOW *pad, int height, const char *q, int from, int dir)
{
    char line[PAD_COLS * 4 + 1];
    for (int k = 0; k < height; k++) {
        int y = ((from + dir * k) % height + height) % height;
        if (mvwinnstr(pad, y, 0, line, PAD_COLS) != ERR && strcasestr(line, q)) return y;
    }
    return -1;
}

static int run_tui(void)
{
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fprintf(stderr, "%s: the interactive display needs a terminal; use --once, --plain or --daemon.\n", PROGNAME);
        return 1;
    }
    if (first_sample() != 0) return collect_failed();
    build_report(1);
    initscr();
    start_color();
    use_default_colors();
    init_pair(CP_OK, COLOR_GREEN, -1);
    init_pair(CP_WARN, COLOR_YELLOW, -1);
    init_pair(CP_CRIT, COLOR_RED, -1);
    init_pair(CP_DIM, COLOR_BLUE, -1);
    init_pair(CP_HEADER, COLOR_BLACK, COLOR_CYAN);
    init_pair(CP_TITLE, COLOR_CYAN, -1);
    init_pair(CP_ALERT, COLOR_WHITE, COLOR_RED);
    cbreak();
    noecho();
    curs_set(0);
    keypad(stdscr, TRUE);
    timeout(200);

    int hdr = has_colors() ? COLOR_PAIR(CP_HEADER) | A_BOLD : A_REVERSE;
    int height = 0, top = 0, left = 0, paused = 0, match = -1, running = 1;
    char query[64] = "", iv[32];
    format_interval(g_cfg.interval, iv, sizeof(iv));
    WINDOW *pad = tui_pad(&g_rep, &height);
    double last = mono_now();

    while (running && pad) {
        int page = LINES > 3 ? LINES - 2 : 1, max_top = height > page ? height - page : 0;
        if (top > max_top) top = max_top;
        if (top < 0) top = 0;
        double elapsed = mono_now() - last;
        long left_secs = g_cfg.interval - (long)elapsed;

        erase();
        attron(hdr);
        mvhline(0, 0, ' ', COLS);
        mvprintw(0, 0, " %s(1)  %s - %s   refresh: %s", PROGNAME, TOOL_TITLE, g_host, iv);
        mvhline(LINES - 1, 0, ' ', COLS);
        mvprintw(LINES - 1, 0, " q:quit  ?:help  /:search  p:pause  %s%s", g_tool.key_help ? g_tool.key_help : "",
                 paused ? "   PAUSED" : "");
        if (!paused) printw("   next: %lds", left_secs > 0 ? left_secs : 0);
        attroff(hdr);
        wnoutrefresh(stdscr);
        if (LINES > 2) pnoutrefresh(pad, top, left, 1, 0, LINES - 2, COLS - 1);
        doupdate();

        int ch = getch(), sample = 0;
        switch (ch) {
        case 'q': case 'Q': running = 0; break;
        case KEY_UP: case 'k': top--; break;
        case KEY_DOWN: case 'j': top++; break;
        case KEY_LEFT: left = left > 8 ? left - 8 : 0; break;
        case KEY_RIGHT: if (left + COLS < PAD_COLS) left += 8; break;
        case KEY_NPAGE: case ' ': top += page; break;
        case KEY_PPAGE: top -= page; break;
        case 'g': case KEY_HOME: top = left = 0; break;
        case 'G': case KEY_END: top = max_top; break;
        case 'L' - '@': clearok(curscr, TRUE); break;
        case 'r': case 'R': sample = 1; break;
        case 'p': case 'P': paused = !paused; sample = !paused; break;
        case '/':
            if (tui_prompt("/", query, sizeof(query)) != 0) break;
            match = top - 1;
            /* fall through */
        case 'n': case 'N':
            if (!query[0]) break;
            match = pad_search(pad, height, query, match + (ch == 'N' ? -1 : 1), ch == 'N' ? -1 : 1);
            if (match >= 0 && (match < top || match >= top + page)) top = match - page / 3;
            if (match >= 0) mvwchgat(pad, match, 0, -1, A_REVERSE, 0, NULL);
            break;
        case '?': case 'h':
            tui_popup("Up/Down j/k    scroll\nLeft/Right     scroll sideways\nPgUp/PgDn      page (Space = page down)\n"
                      "g / G          top / bottom\n/  n  N        search, next, previous\nr              refresh now\n"
                      "p              pause / resume\nCtrl-L         redraw\nq              quit");
            break;
        default:
            if (ch != ERR && ch != KEY_RESIZE && g_tool.key) sample = g_tool.key(ch);
        }
        if (g_stop) break;
        if (sample || (!paused && elapsed >= (double)g_cfg.interval)) {
            if (g_tool.collect() == 0) build_report(1);
            WINDOW *np = tui_pad(&g_rep, &height);
            if (np) { delwin(pad); pad = np; }
            last = mono_now();
        }
    }
    if (pad) delwin(pad);
    endwin();
    return 0;
}
#endif

/* ---------------------------------------------------------------------
 * Command line
 * ------------------------------------------------------------------- */

typedef struct { int daemon, once, plain, replay; const char *config, *since, *until; } Cli;

static void print_settings(int core)
{
    const Setting *s;
    int ncore = (int)(sizeof(kCoreSettings) / sizeof(kCoreSettings[0])) - 1;
    for (int i = core ? 0 : ncore; (s = setting_at(i)) != NULL && (!core || i < ncore); i++) {
        char opt[64];
        snprintf(opt, sizeof(opt), "%c%c%c --%s%s%s", s->shrt ? '-' : ' ', s->shrt ? s->shrt : ' ', s->shrt ? ',' : ' ',
                 s->lng, s->type == ST_BOOL ? "" : " ", s->type == ST_BOOL ? "" : s->arg);
        printf("  %-32s %s\n", opt, s->help);
    }
}

static void usage(void)
{
    printf("%s %s - %s\n\nUsage: %s [options]\n\n", PROGNAME, VERSION, g_tool.summary, PROGNAME);
    printf("Modes (default: interactive display):\n"
           "  -d, --daemon                     Log a snapshot every interval, for systemd (SIGHUP reloads)\n"
           "  -o, --once                       Print one snapshot and exit\n"
           "  -p, --plain                      Watch without ncurses (try it if the display looks garbled)\n"
           "  -R, --replay                     Print logged snapshots and exit\n"
           "  -s, --since WHEN                 With --replay: from YYYY-MM-DD[ HH:MM[:SS]], today, yesterday or 2h (ago)\n"
           "  -u, --until WHEN                 With --replay: up to then, in the same forms\n");
    if (g_tool.extra_help) printf("\n%s", g_tool.extra_help);
    if (g_tool.settings) { printf("\n%s options:\n", PROGNAME); print_settings(0); }
    printf("\nCommon options:\n");
    print_settings(1);
    printf("  -c, --config FILE                Read settings from FILE\n"
           "  -h, --help                       Show this help\n"
           "  -v, --version                    Show the version\n\n"
           "Every setting can also go in a config file (%s for the\n"
           "daemon, ~/.config/%s/%s.conf otherwise) or the environment, as\n"
           "%s_<OPTION>, e.g. %s_INTERVAL=1m.\n", SYSTEM_CONFIG, PROGNAME, PROGNAME, ENVPREFIX, ENVPREFIX);
}

static int is_opt(const char *a, char shrt, const char *lng)
{
    return (shrt && a[0] == '-' && a[1] == shrt && !a[2]) || (a[0] == '-' && a[1] == '-' && strcmp(a + 2, lng) == 0);
}

/* 0 = go on, 1 = handled (--help/--version), -1 = error (reported).
 * Runs twice: first to find --config, then (apply) over the config. */
static int parse_cli(int argc, char **argv, Cli *cli, int apply)
{
    memset(cli, 0, sizeof(*cli));
    for (int i = 1; i < argc; i++) {
        char *a = argv[i], *val = NULL, name[64];
        const char **dst = NULL;
        const Setting *s = NULL;
        if (is_opt(a, 'd', "daemon")) { cli->daemon = 1; continue; }
        if (is_opt(a, 'o', "once")) { cli->once = 1; continue; }
        if (is_opt(a, 'p', "plain")) { cli->plain = 1; continue; }
        if (is_opt(a, 'R', "replay")) { cli->replay = 1; continue; }
        if (is_opt(a, 'h', "help")) { usage(); return 1; }
        if (is_opt(a, 'v', "version")) { printf("%s %s\n", PROGNAME, VERSION); return 1; }
        if (g_tool.option) {
            int rc = g_tool.option(argc, argv, &i);
            if (rc < 0) return -1;
            if (rc > 0) continue;
        }
        copy_str(name, sizeof(name), a);        /* --name=value */
        if (strncmp(a, "--", 2) == 0 && (val = strchr(a, '=')) != NULL) {
            if ((size_t)(val - a) < sizeof(name)) name[val - a] = '\0';
            val++;
        }
        if (is_opt(name, 'c', "config")) dst = &cli->config;
        else if (is_opt(name, 's', "since")) dst = &cli->since;
        else if (is_opt(name, 'u', "until")) dst = &cli->until;
        else for (int k = 0; (s = setting_at(k)) != NULL; k++)
            if (is_opt(name, s->shrt, s->lng)) break;
        if (!dst && !s) {
            fprintf(stderr, "%s: unknown option '%s' (see --help)\n", PROGNAME, a);
            return -1;
        }
        if (!val && s && s->type == ST_BOOL) val = "1";
        if (!val && ++i < argc) val = argv[i];
        if (!val) { fprintf(stderr, "%s: option '%s' needs a value\n", PROGNAME, a); return -1; }
        if (dst) *dst = val;
        char err[256];
        if (s && apply && set_value(s, val, err, sizeof(err)) != 0) {
            fprintf(stderr, "%s: --%s: %s\n", PROGNAME, s->lng, err);
            return -1;
        }
    }
    return 0;
}

static void pick_logdir(int daemon)
{
    const char *home = getenv("HOME");
    if (g_cfg.logdir[0]) copy_str(g_logdir, sizeof(g_logdir), g_cfg.logdir);
    else if (daemon || access(DEFAULT_LOGDIR, daemon ? W_OK : R_OK) == 0 || !home || !*home)
        copy_str(g_logdir, sizeof(g_logdir), DEFAULT_LOGDIR);
    else snprintf(g_logdir, sizeof(g_logdir), "%s/%s", home, FALLBACK_LOGDIR);
}

static int moncore_main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
    setlocale(LC_NUMERIC, "C");                 /* "1,5" would break JSON, CSV and /proc parsing */
    g_utf8 = strcmp(nl_langinfo(CODESET), "UTF-8") == 0;
    const char *root = getenv(ENVPREFIX "_SYSROOT");
    if (root) copy_str(g_sysroot, sizeof(g_sysroot), root);

    Cli cli;
    int rc = parse_cli(argc, argv, &cli, 0);
    if (rc) return rc > 0 ? 0 : 2;
    if (cli.daemon + cli.once + cli.plain + cli.replay > 1) {
        fprintf(stderr, "%s: choose only one of --daemon, --once, --plain and --replay\n", PROGNAME);
        return 2;
    }
    if ((cli.since || cli.until) && !cli.replay) {
        fprintf(stderr, "%s: --since/--until only apply to --replay\n", PROGNAME);
        return 2;
    }
    if (cli.config) {
        if (config_load(cli.config) != 0) {
            fprintf(stderr, "%s: cannot read config file '%s': %s\n", PROGNAME, cli.config, strerror(errno));
            return 2;
        }
    } else {
        /* The daemon's 5m interval must not slow down the interactive view,
         * so only --daemon (and --replay, for its log dir) reads it. */
        if (cli.daemon || cli.replay) config_load(SYSTEM_CONFIG);
        const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
        char path[PATH_MAX] = "";
        if (xdg && *xdg) snprintf(path, sizeof(path), "%s/" PROGNAME "/" PROGNAME ".conf", xdg);
        else if (home && *home) snprintf(path, sizeof(path), "%s/.config/" PROGNAME "/" PROGNAME ".conf", home);
        if (path[0] && !cli.daemon) config_load(path);
    }
    env_load();
    if (parse_cli(argc, argv, &cli, 1) != 0) return 2;

    gethostname(g_host, sizeof(g_host) - 1);
    struct utsname un;
    if (uname(&un) == 0) copy_str(g_kernel, sizeof(g_kernel), un.release);

    if (g_tool.action && (rc = g_tool.action()) >= 0) return rc;
    pick_logdir(cli.daemon);
    if (cli.replay) {
        time_t now = time(NULL), since = 0, until = (time_t)253402214400LL;    /* 9999-12-31 */
        if ((cli.since && parse_when(cli.since, now, 0, &since) != 0) ||
            (cli.until && parse_when(cli.until, now, 1, &until) != 0)) {
            fprintf(stderr, "%s: invalid --since/--until time (use YYYY-MM-DD[ HH:MM[:SS]], today, yesterday, 2h)\n", PROGNAME);
            return 2;
        }
        return run_replay(since, until);
    }
    if (cli.once) return run_once();
    if (cli.daemon) return run_daemon(argv);
#ifdef USE_NCURSES
    if (!cli.plain) return run_tui();
#endif
    return run_plain();
}

#endif /* MONCORE_H */
