#!/bin/sh
PATH="/usr/local/bin:$PATH"
export PATH
config_dir="${XDG_CONFIG_HOME:-$HOME/.config}/totchka"
xbindkeys -f "$config_dir/menu.keys"
exec "$HOME/.local/bin/totchka" -c "$config_dir/config"
