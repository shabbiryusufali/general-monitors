#!/bin/bash
# update-repo-index.sh - regenerate Packages, Packages.gz and Release for the
# packages in pool/. Requires dpkg-dev.
#
# Usage: ./scripts/update-repo-index.sh
#        GPG_KEY=<key-id> ./scripts/update-repo-index.sh     also sign it
set -euo pipefail
export LC_ALL=C
cd "$(dirname "$0")/.."
name="$(dpkg-parsechangelog -SSource)"

dpkg-scanpackages --multiversion pool/ > Packages
gzip -9 -n -k -f Packages

sums() { for f in Packages Packages.gz; do echo " $("$1" $f | cut -d' ' -f1) $(stat -c %s $f) $f"; done; }
cat > Release <<END
Origin: $name
Label: $name
Suite: stable
Codename: stable
Date: $(date -u -R)
Architectures: amd64 arm64
Description: $name apt repository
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
