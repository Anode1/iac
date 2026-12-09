#!/bin/sh
# service.sh: keep a bridge running as a systemd user service, across logins
# and reboots.
#
#   sh scripts/service.sh mail|telegram            install, enable and start
#   sh scripts/service.sh mail|telegram remove     stop, disable and delete
#
# The unit is ~/.config/systemd/user/iac-<bridge>.service. It restarts the
# bridge 30 s after any exit. The bridge reads its settings from
# ~/.config/iac/<bridge>, which must exist first. With `loginctl enable-linger`
# the service also runs while you are logged out.
#
# Tests point IAC_UNITS and IAC_SYSTEMCTL elsewhere.
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
case ${1:-} in
    mail)     prog=$root/examples/mail_bridge.py ;;
    telegram) prog=$root/examples/tg_bridge.sh ;;
    *) echo "usage: service.sh mail|telegram [remove]" >&2; exit 1 ;;
esac
name=iac-$1
conf=${XDG_CONFIG_HOME:-$HOME/.config}/iac/$1
units=${IAC_UNITS:-${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user}
sc() { ${IAC_SYSTEMCTL:-systemctl --user} "$@"; }
# A value inside a quoted systemd string: backslash and quote escaped, % doubled;
# in ExecStart a $ is doubled too.
esc()  { printf '%s' "$1" | sed 's/[\\"]/\\&/g; s/%/%%/g'; }
escx() { esc "$1" | sed 's/\$/$$/g'; }

if [ "${2:-}" = remove ]; then
    sc disable --now "$name.service" 2>/dev/null || true
    rm -f "$units/$name.service"
    sc daemon-reload
    echo "removed $name.service"
    exit 0
fi
[ $# -eq 1 ] || { echo "usage: service.sh mail|telegram [remove]" >&2; exit 1; }
[ -r "$conf" ] || { echo "service: write $conf first (the settings are listed at the top of $prog)" >&2; exit 1; }
[ -x "$root/iac" ] || { echo "service: build iac first: make" >&2; exit 1; }

mkdir -p "$units"
cat >"$units/$name.service" <<UNIT
[Unit]
Description=iac $1 bridge
After=network-online.target

[Service]
Environment="PATH=$(esc "$PATH")" "IAC=$(esc "$root/iac")"
ExecStart="$(escx "$prog")"
Restart=always
RestartSec=30

[Install]
WantedBy=default.target
UNIT
sc daemon-reload
sc enable "$name.service" >/dev/null 2>&1 || sc enable "$name.service"
sc restart "$name.service"
echo "running $name.service   (log: journalctl --user -u $name -f)"
case $(loginctl show-user "$(id -un)" -p Linger 2>/dev/null) in
    Linger=yes) ;;
    *) echo "note    it stops when you log out; to keep it up: loginctl enable-linger" ;;
esac
