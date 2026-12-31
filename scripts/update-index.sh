#!/bin/bash
# update-index.sh - builds the bundle package if pool/ doesn't have this
# version yet, then regenerates Packages, Packages.gz and Release.
# Requires dpkg-dev and debhelper.
#
# Usage: ./scripts/update-index.sh
#        GPG_KEY=<key-id> ./scripts/update-index.sh     also sign the index
set -euo pipefail
export LC_ALL=C
cd "$(dirname "$0")/.."

version="$(dpkg-parsechangelog -l package/debian/changelog -SVersion)"
deb="general-monitors_${version}_all.deb"
if [ ! -e "pool/main/$deb" ]; then
    (cd package && dpkg-buildpackage -us -uc -b)
    mv "$deb" pool/main/
    rm -f general-monitors_*.buildinfo general-monitors_*.changes
fi

dpkg-scanpackages --multiversion pool/ > Packages
gzip -9 -n -k -f Packages
sums() { for f in Packages Packages.gz; do echo " $("$1" $f | cut -d' ' -f1) $(stat -c %s $f) $f"; done; }
cat > Release <<END
Origin: general-monitors
Label: general-monitors
Suite: stable
Codename: stable
Date: $(date -u -R)
Architectures: amd64 arm64
Description: cpumon, memmon, netmon, gpumon, diskmon, usbmon and sensormon
SHA256:
$(sums sha256sum)
END

rm -f InRelease Release.gpg
if [ -n "${GPG_KEY:-}" ]; then
    gpg --batch --yes -u "$GPG_KEY" --clearsign -o InRelease Release
    gpg --batch --yes -u "$GPG_KEY" -abs -o Release.gpg Release
    gpg --batch --yes --export "$GPG_KEY" > archive-keyring.gpg
fi
echo "Indexed $(grep -c '^Package:' Packages) packages"
