#!/bin/bash
# Serves this repository as an apt source on localhost and installs the
# bundle from it with install.sh. Changes the system it runs on, so use it in
# CI or a throwaway container. Usage: sudo tests/install-test.sh
set -euo pipefail
cd "$(dirname "$0")/.."
mapfile -t monitors < <(awk '!/^#/ && NF {print $1}' repos.txt)

# every monitor is in the bundle and in the pool, for both architectures
for name in "${monitors[@]}"; do
    grep -Eq "^(Depends:| )+ *$name,$" package/debian/control || { echo "$name is not in the bundle" >&2; exit 1; }
    grep -q "$name" package/general-monitors || { echo "$name is not in the general-monitors command" >&2; exit 1; }
    for arch in amd64 arm64; do
        compgen -G "pool/main/${name}_*_$arch.deb" >/dev/null || { echo "no $arch package of $name" >&2; exit 1; }
    done
done

python3 -m http.server --bind 127.0.0.1 8765 >/dev/null 2>&1 &
server=$!
trap 'kill $server' EXIT
sleep 1
GENERAL_MONITORS_URL=http://127.0.0.1:8765 sh install.sh

for name in "${monitors[@]}"; do
    "$name" --version
    "$name" --once --format json | python3 -m json.tool >/dev/null
    if [ -d /run/systemd/system ]; then
        systemctl is-active --quiet "$name" || { systemctl status "$name"; exit 1; }
    fi
done
apt-config dump | grep -q 'origin=general-monitors'
general-monitors update
echo "All installed and working."
