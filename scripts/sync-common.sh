#!/bin/bash
# sync-common.sh - copies the shared code in common/ to the monitors that use
# it, checked out next to this repository. Review and release each as usual.
#
# Usage: ./scripts/sync-common.sh [--check]     --check only reports differences
set -euo pipefail
cd "$(dirname "$0")/.."
rc=0
for tool in netmon gpumon diskmon usbmon sensormon; do
    dir="../$tool"
    [ -d "$dir/src" ] || { echo "$tool: not checked out at $dir, skipping"; continue; }
    for f in moncore.h tests/lib.sh tests/pty-test.py scripts/build-deb.sh scripts/bump-version.sh scripts/update-repo-index.sh; do
        to="$dir/$f"
        [ "$f" = moncore.h ] && to="$dir/src/$f"
        cmp -s "common/$f" "$to" && continue
        if [ "${1:-}" = --check ]; then echo "$tool: $f differs"; rc=1; else cp "common/$f" "$to"; echo "$tool: updated $f"; fi
    done
done
exit $rc
