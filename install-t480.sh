#!/bin/sh
set -eu
cd "$(dirname "$0")"
[ "$(uname -s)" = FreeBSD ] || { echo "Expected FreeBSD" >&2; exit 1; }
PATH="/usr/local/bin:$PATH"
export PATH
if [ -f /usr/local/include/X11/Xlib.h ]; then
    export X11_PREFIX=/usr/local
fi
for cmd in cc st dmenu_run xbindkeys xsetroot startx; do
    command -v "$cmd" >/dev/null || { echo "Missing on T480: $cmd" >&2; exit 1; }
done
sh build.sh
./totchka -n -c config
cfg="${XDG_CONFIG_HOME:-$HOME/.config}/totchka"
mkdir -p "$cfg" "$HOME/.local/bin"
backup=$(mktemp -d "$HOME/totchka-backup.XXXXXXXX")
for f in config menu.keys; do
    if [ -f "$cfg/$f" ]; then cp -p "$cfg/$f" "$backup/$f"; fi
done
if [ -f "$HOME/.xinitrc" ]; then cp -p "$HOME/.xinitrc" "$backup/xinitrc"; fi
if [ -f "$HOME/.local/bin/totchka" ]; then cp -p "$HOME/.local/bin/totchka" "$backup/totchka"; fi
install -m 755 totchka "$HOME/.local/bin/totchka"
install -m 644 config menu.keys "$cfg/"
install -m 755 xinitrc "$HOME/.xinitrc"
echo "Installed totchka. Backup: $backup"
