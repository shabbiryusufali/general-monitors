#!/bin/bash
# bump-version.sh - set a new version in VERSION, debian/changelog and the
# man page. Then run ./scripts/build-deb.sh.
#
# Usage: ./scripts/bump-version.sh 1.2 ["Changelog entry" ...]
set -euo pipefail
cd "$(dirname "$0")/.."
new="${1:?usage: $0 <new-version> [\"changelog entry\" ...]}"
shift
[[ "$new" =~ ^[0-9]+(\.[0-9]+)+$ ]] || { echo "error: '$new' doesn't look like 1.2 or 1.2.3" >&2; exit 1; }
name="$(dpkg-parsechangelog -SSource)"
old="$(dpkg-parsechangelog -SVersion)"
dpkg --compare-versions "$new-1" gt "$old" || { echo "error: $new is not newer than $old" >&2; exit 1; }
[ $# -gt 0 ] || set -- "New release."

echo "$new" > VERSION
{
    printf '%s (%s-1) unstable; urgency=medium\n\n' "$name" "$new"
    printf '%s\n' "$@" | while read -r line; do echo "$line" | fold -s -w 74 | sed '1s/^/  * /; 2,$s/^/    /; s/ *$//'; done
    printf '\n -- %s  %s\n\n' "$(sed -n 's/^Maintainer: //p' debian/control)" "$(LC_ALL=C date -R)"
    cat debian/changelog
} > debian/changelog.new
mv debian/changelog.new debian/changelog
sed -i "1s/.*/.TH ${name^^} 1 \"$(date +%Y-%m-%d)\" \"$name $new\" \"User Commands\"/" "man/$name.1"
echo "$name is now $new"
