#!/bin/bash
# build-deb.sh - build the package with the packaging in debian/, put it in
# pool/main and refresh the apt index, so this repository can be used as an
# apt source as it is.
#
# Usage: ./scripts/build-deb.sh            for this machine's architecture
#        ./scripts/build-deb.sh arm64      cross-build (needs crossbuild-essential-arm64
#                                          and the :arm64 -dev packages; skips the tests)
#
# Requires: build-essential debhelper pkg-config libncurses-dev zlib1g-dev
set -euo pipefail
cd "$(dirname "$0")/.."

name="$(dpkg-parsechangelog -SSource)"
version="$(dpkg-parsechangelog -SVersion)"
arch="${1:-$(dpkg --print-architecture)}"

if [ "$arch" = "$(dpkg --print-architecture)" ]; then
    dpkg-buildpackage -us -uc -b
else
    make clean
    DEB_BUILD_OPTIONS=nocheck dpkg-buildpackage -us -uc -b -d -a"$arch"
    make clean      # or the next "make" would keep the $arch program
fi
deb="../${name}_${version}_${arch}.deb"
if command -v lintian >/dev/null; then lintian --fail-on error "$deb"; fi
mkdir -p pool/main
cp "$deb" pool/main/
./scripts/update-repo-index.sh
echo "Published pool/main/$(basename "$deb"). Commit it, and general-monitors picks it up within a day."
