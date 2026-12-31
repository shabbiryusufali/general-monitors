# general-monitors

A family of small Linux monitors for the terminal, from one apt source:

| Monitor | Shows |
|---|---|
| [cpumon](https://github.com/shabbiryusufali/cpumon) | CPU usage per core, load, pressure, frequency, top processes |
| [memmon](https://github.com/shabbiryusufali/memmon-apt) | memory, swap, pressure, OOM kills, largest processes |
| [netmon](https://github.com/shabbiryusufali/netmon) | network traffic, listening ports, and `netmon --kill 8083` to free a port |
| [gpumon](https://github.com/shabbiryusufali/gpumon) | NVIDIA, AMD and Intel GPUs: use, memory, temperature, processes |
| [diskmon](https://github.com/shabbiryusufali/diskmon) | disk space, disk activity and latency, temperatures, RAID health |
| [usbmon](https://github.com/shabbiryusufali/usbmon) | USB devices, speeds, power, connect and disconnect events |
| [sensormon](https://github.com/shabbiryusufali/sensormon) | temperatures, fans, power, batteries, CPU heat throttling |

Each one has a live display (run it by name), one-shot reports (`--once`) as
text, JSON or CSV, and a service that keeps daily logs and raises alerts.

## Install everything

```bash
curl -fsSL https://raw.githubusercontent.com/shabbiryusufali/general-monitors/main/install.sh | sudo sh
```

or by hand:

```bash
echo "deb [trusted=yes] https://raw.githubusercontent.com/shabbiryusufali/general-monitors/main/ ./" | \
    sudo tee /etc/apt/sources.list.d/general-monitors.list
sudo apt update
sudo apt install general-monitors
```

`general-monitors` is a package that depends on all the others. To pick and
choose, install single ones instead: `sudo apt install netmon diskmon`.

For amd64 and arm64, on Ubuntu 22.04 / Debian 12 or later.

## Updates

- `sudo apt update && sudo apt upgrade` updates the monitors with everything
  else. New monitors added to the family arrive the same way.
- Where unattended-upgrades is active (Ubuntu's default), they update by
  themselves. On Debian: `sudo apt install unattended-upgrades`.
- `general-monitors update` updates just these, right now.

`general-monitors` by itself lists what is installed and what is running.
Installing starts all seven background loggers, one snapshot every 5 minutes
to `/var/log/<name>/`, kept for 30 days. If you only want the live displays:
`general-monitors disable`.

## Remove

```bash
sudo apt purge general-monitors && sudo apt autoremove
sudo rm /etc/apt/sources.list.d/general-monitors.list
```

## How it works

The main branch of this repository *is* the apt source: `pool/` holds the
packages of every monitor, next to the index (`Packages`, `Release`). Every
monitor's own repository is a small apt source in the same way.

The [Update packages](.github/workflows/update.yml) workflow runs daily, looks
at the repositories in [repos.txt](repos.txt), copies packages that aren't
here yet (checking their checksums) and refreshes the index. So to release a
new version of a monitor, build and push it in its own repository:

```bash
./scripts/bump-version.sh 1.1 "What changed"
./scripts/build-deb.sh && ./scripts/build-deb.sh arm64
git add -A && git commit -m "Release 1.1" && git push
```

It turns up here within a day, or at once with Actions → Update packages →
Run workflow. The repositories have to be public for that. GitHub pauses
scheduled workflows after 60 days without a commit; the same button wakes it.

| | |
|---|---|
| `repos.txt` | the monitors and where they live |
| `pool/`, `Packages`, `Release` | the apt source |
| `package/` | the `general-monitors` package |
| `common/` | code shared by netmon, gpumon, diskmon, usbmon and sensormon; `scripts/sync-common.sh` copies it to them |
| `scripts/collect.py`, `scripts/update-index.sh` | what the workflow runs |
| `tests/install-test.sh` | installs the bundle from a local copy of the source (for CI) |

### Adding a monitor

1. Add it to `repos.txt`, and to `package/debian/control` and
   `package/general-monitors`.
2. Add an entry with a higher version to `package/debian/changelog`.
3. Push. Everyone with the bundle installed gets it with their next upgrade.

### Signing

The source is unsigned, hence `trusted=yes`: you trust GitHub and HTTPS. To
sign it, add an ASCII-armored private GPG key without a passphrase as the
Actions secret `APT_SIGNING_KEY`. The next update signs the index and adds
`archive-keyring.gpg`, and running `install.sh` again switches to it.

Public domain ([Unlicense](LICENSE)).
