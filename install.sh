#!/bin/sh
# Adds the general-monitors apt source and installs all the monitors.
#
#   curl -fsSL https://raw.githubusercontent.com/shabbiryusufali/general-monitors/main/install.sh | sudo sh
#
# To undo:  sudo apt purge general-monitors && sudo apt autoremove
#           sudo rm /etc/apt/sources.list.d/general-monitors.list
set -eu

URL="${GENERAL_MONITORS_URL:-https://raw.githubusercontent.com/shabbiryusufali/general-monitors/main}"
LIST=/etc/apt/sources.list.d/general-monitors.list
KEY=/usr/share/keyrings/general-monitors.gpg

[ "$(id -u)" = 0 ] || { echo "Please run this as root (with sudo)." >&2; exit 1; }
command -v apt-get >/dev/null || { echo "This needs apt (Debian, Ubuntu and relatives)." >&2; exit 1; }
case "$(dpkg --print-architecture)" in
    amd64|arm64) ;;
    *) echo "There are only packages for amd64 and arm64." >&2; exit 1 ;;
esac

if curl -fsSL "$URL/archive-keyring.gpg" -o "$KEY.new" 2>/dev/null; then
    mv "$KEY.new" "$KEY"
    options="signed-by=$KEY"
else
    options="trusted=yes"       # not signed: trust rests on HTTPS and GitHub
fi
echo "deb [$options] $URL/ ./" > "$LIST"
apt-get update
apt-get install -y general-monitors
general-monitors update         # in case older ones were installed already
echo
general-monitors
