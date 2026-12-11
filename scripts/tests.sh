#!/usr/bin/env bash
# tests.sh: tests of setup.sh and service.sh, the two scripts that join the
# board, the scheduler and the bridges on one machine. Hermetic: a temp home,
# a temp unit directory, and a stub for systemctl.
#
# Usage:  bash scripts/tests.sh [path-to-iac]      (default ./iac)
# Exit:   0 all passed, 1 a test failed

IAC=${1:-./iac}
case $IAC in /*) ;; *) IAC=$(cd "$(dirname "$IAC")" && pwd)/$(basename "$IAC") ;; esac
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(dirname "$HERE")
T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT

pass=0 fail=0
ok()   { if printf '%s' "$3" | grep -qF -- "$2"; then pass=$((pass+1)); echo "  ok   $1"; else fail=$((fail+1)); echo "  FAIL $1: expected '$2' in: [$3]"; fi; }
okeq() { if [ "$2" = "$3" ]; then pass=$((pass+1)); echo "  ok   $1"; else fail=$((fail+1)); echo "  FAIL $1: expected '$2', got '$3'"; fi; }

echo "setup and service scripts"
# setup links the board and writes the scheduler wrapper; a room path with shell characters stays one word
room="$T/ro\$(touch $T/PWNED)'om"
mkdir -p "$T/home" "$room"
out=$(HOME=$T/home XDG_CONFIG_HOME=$T/home/.config sh "$HERE/setup.sh" "$room" 2>&1); okeq "setup: exit 0" 0 $?
okeq "setup: iac is linked" "$ROOT/iac" "$(readlink "$T/home/.local/bin/iac")"
w=$T/home/.local/bin/sched
run() { env -u IAC_ROOM -u IAC -u TIME_MAILER HOME=$T/home XDG_CONFIG_HOME=$T/home/.config "$@"; }
if [ "$(uname -s)" = Darwin ] || { command -v flock >/dev/null 2>&1 && command -v systemd-analyze >/dev/null 2>&1; }; then
    ok "setup: the wrapper runs the scheduler" "no tasks" "$(run IAC_TASKS=$T/none "$w" list 2>&1)"
fi
okeq "setup: the room path is not evaluated" no "$([ -e "$T/PWNED" ] && echo yes || echo no)"
# a room that setup creates is private to its owner
HOME=$T/home XDG_CONFIG_HOME=$T/home/.config sh "$HERE/setup.sh" >/dev/null 2>&1
okeq "setup: the default room is created with mode 700" "drwx------" "$(ls -ld "$T/home/.iac/room" | cut -c1-10)"
# the wrapper names the mail bridge as the scheduler's mailer once the bridge has settings, and not before
mailer() { run sh -c "sed '\$d' '$w' >'$T/w.sh'; . '$T/w.sh'; printf %s \"\${TIME_MAILER:-none}\""; }
okeq "wrapper: no mail settings, no mailer chosen" none "$(mailer)"
mkdir -p "$T/home/.config/iac"; : >"$T/home/.config/iac/mail"
okeq "wrapper: with mail settings, the mail bridge is the mailer" "$ROOT/bridges/mail_bridge.py" "$(mailer)"
okeq "wrapper: TIME_MAILER set by the user wins" mine "$(run TIME_MAILER=mine sh -c "sed '\$d' '$w' >'$T/w.sh'; . '$T/w.sh'; printf %s \"\$TIME_MAILER\"")"

# the service script writes a unit that starts the bridge with the built iac, and takes it out again
printf '#!/bin/sh\necho "$*" >>"%s/sc.log"\n' "$T" >"$T/systemctl"; chmod +x "$T/systemctl"
svc() { XDG_CONFIG_HOME=$T/cfg IAC_UNITS=$T/units IAC_SYSTEMCTL=$T/systemctl IAC_SERVICE_BACKEND=systemd sh "$HERE/service.sh" "$@" 2>&1; }
out=$(svc mail); okeq "service: refused without the settings file" 1 $?; ok "service: names the file" "$T/cfg/iac/mail first" "$out"
mkdir -p "$T/cfg/iac"; : >"$T/cfg/iac/mail"
out=$(svc mail); okeq "service: installed" 0 $?
unit=$(cat "$T/units/iac-mail.service" 2>/dev/null)
ok "service: runs the bridge" "ExecStart=\"$ROOT/bridges/mail_bridge.py\"" "$unit"; ok "service: with the built iac" "\"IAC=$ROOT/iac\"" "$unit"
ok "service: restarts it" "Restart=always" "$unit"; ok "service: starts at login" "WantedBy=default.target" "$unit"
ok "service: enabled" "enable iac-mail.service" "$(cat "$T/sc.log")"; ok "service: started" "restart iac-mail.service" "$(cat "$T/sc.log")"
# a quote or a percent sign in PATH stays inside its quoted string
out=$(PATH="$PATH:/x\"y%z" svc mail); ok "service: PATH is escaped for systemd" '/x\"y%%z"' "$(cat "$T/units/iac-mail.service")"
svc mail remove >/dev/null; okeq "service remove: the unit is gone" no "$([ -e "$T/units/iac-mail.service" ] && echo yes || echo no)"
ok "service remove: stopped and disabled" "disable --now iac-mail.service" "$(cat "$T/sc.log")"
out=$(svc bogus); okeq "service: unknown bridge is an error" 1 $?
: >"$T/cfg/iac/telegram"; svc telegram >/dev/null
ok "service: the Telegram bridge" "ExecStart=\"$ROOT/bridges/tg_bridge.sh\"" "$(cat "$T/units/iac-telegram.service" 2>/dev/null)"

# on macOS the same bridge is a launchd agent that restarts and is loaded into the desktop session
printf '#!/bin/sh\necho "$*" >>"%s/lc.log"\n' "$T" >"$T/launchctl"; chmod +x "$T/launchctl"
lsvc() { HOME=$T/home XDG_CONFIG_HOME=$T/cfg IAC_UNITS=$T/agents IAC_LAUNCHCTL=$T/launchctl IAC_SERVICE_BACKEND=launchd sh "$HERE/service.sh" "$@" 2>&1; }
out=$(lsvc mail); okeq "launchd service: installed" 0 $?
unit=$(cat "$T/agents/iac-mail.plist" 2>/dev/null)
ok "launchd service: runs the bridge" "<array><string>$ROOT/bridges/mail_bridge.py</string></array>" "$unit"; ok "launchd service: with the built iac" "<key>IAC</key><string>$ROOT/iac</string>" "$unit"
ok "launchd service: restarts it" "<key>KeepAlive</key><true/>" "$unit"; ok "launchd service: starts at login" "<key>RunAtLoad</key><true/>" "$unit"
ok "launchd service: loaded" "bootstrap gui/$(id -u) $T/agents/iac-mail.plist" "$(cat "$T/lc.log")"
if command -v plutil >/dev/null 2>&1; then plutil -lint "$T/agents/iac-mail.plist" >/dev/null 2>&1; okeq "launchd service: plutil accepts the agent" 0 $?; fi
out=$(PATH="$PATH:/x&y<z" lsvc mail); ok "launchd service: PATH is escaped for XML" '/x&amp;y&lt;z</string>' "$(cat "$T/agents/iac-mail.plist")"
: >"$T/lc.log"; lsvc mail remove >/dev/null; okeq "launchd service remove: the agent is gone" no "$([ -e "$T/agents/iac-mail.plist" ] && echo yes || echo no)"
ok "launchd service remove: unloaded" "bootout gui/$(id -u)/iac-mail" "$(cat "$T/lc.log")"

echo "---- $pass passed, $fail failed"
[ "$fail" -eq 0 ]
