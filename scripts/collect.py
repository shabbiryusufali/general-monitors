#!/usr/bin/env python3
"""Copies new packages from the repositories in repos.txt into pool/main.

Each repository is an apt source of its own (Packages + pool/). Packages
that aren't here yet are downloaded and checked against the SHA256 in that
index. A published version never changes: if a repository offers a different
file under a name that's already here, ours stays and you get a warning.
Repositories that can't be read (private, or not pushed yet) are skipped.

Usage: scripts/collect.py [--base URL-OR-DIRECTORY]
       the default base is https://raw.githubusercontent.com; with a
       directory, BASE/<repo name>/ is read (for local checkouts)
"""
import argparse
import hashlib
import pathlib
import re
import sys
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parent.parent
POOL = ROOT / "pool" / "main"


def warn(text):
    print(f"::warning::{text}", file=sys.stderr)


def read(base, repo, path):
    if re.match(r"https?://", base):
        with urllib.request.urlopen(f"{base}/{repo}/main/{path}", timeout=60) as r:
            return r.read()
    return (pathlib.Path(base) / repo.split("/")[1] / path).read_bytes()


def stanzas(text):
    for block in text.split("\n\n"):
        fields = dict(re.findall(r"^([A-Za-z0-9-]+): (.*)$", block, re.M))
        if fields:
            yield fields


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", default="https://raw.githubusercontent.com")
    base = ap.parse_args().base
    POOL.mkdir(parents=True, exist_ok=True)
    problems = 0
    for line in (ROOT / "repos.txt").read_text().splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        name, repo = line.split()
        try:
            index = read(base, repo, "Packages").decode()
        except OSError as e:
            warn(f"skipping {repo}: {e} (is it public, with a Packages file on main?)")
            continue
        for p in stanzas(index):
            filename = p.get("Filename", "")
            deb = pathlib.PurePosixPath(filename).name
            # only this repository's own package, from its own pool
            if p.get("Package") != name or not re.fullmatch(r"(\./)?pool/main/[A-Za-z0-9._+~-]+\.deb", filename):
                warn(f"{repo}: ignoring unexpected package {p.get('Package')} ({filename})")
                problems += 1
                continue
            target = POOL / deb
            if target.exists():
                if hashlib.sha256(target.read_bytes()).hexdigest() != p["SHA256"]:
                    warn(f"{repo}: {deb} was rebuilt without a new version; keeping the published one")
                continue
            try:
                data = read(base, repo, filename)
            except OSError as e:
                warn(f"{repo}: cannot fetch {deb}: {e}")
                problems += 1
                continue
            if hashlib.sha256(data).hexdigest() != p["SHA256"]:
                warn(f"{repo}: {deb} doesn't match its checksum, not using it")
                problems += 1
                continue
            target.write_bytes(data)
            print(f"added {deb}")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
