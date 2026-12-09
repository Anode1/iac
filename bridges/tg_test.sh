#!/usr/bin/env bash
# tg_test.sh: end-to-end tests of tg_bridge.sh against a local stand-in for
# Telegram's Bot API (getMe, getUpdates, sendMessage), so both directions are
# exercised with no account and no network.
#
# Usage:  bash bridges/tg_test.sh [path-to-iac]      (default ./iac)
# Exit:   0 all passed, 1 a test failed, 77 skipped (a tool this needs is absent)

IAC=${1:-./iac}
case $IAC in /*) ;; *) IAC=$(cd "$(dirname "$IAC")" && pwd)/$(basename "$IAC") ;; esac
HERE=$(cd "$(dirname "$0")" && pwd)
for tool in curl python3 base64 setsid; do
    command -v "$tool" >/dev/null 2>&1 || { echo "SKIP telegram bridge: no $tool"; exit 77; }
done

T=$(mktemp -d) || exit 1
pids=''
trap 'for p in $pids; do kill -TERM -- "-$p" 2>/dev/null; done; rm -rf "$T"' EXIT
export IAC IAC_ROOM=$T/room TG_CONF=$T/none

# The stand-in: token "good" is accepted, updates come from $T/updates (one JSON
# object per line), every sendMessage is appended to $T/sent.
cat >"$T/api.py" <<'PY'
import sys, json, time, urllib.parse
from http.server import BaseHTTPRequestHandler, HTTPServer
d = sys.argv[1]
class H(BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def reply(self, obj):
        b = json.dumps(obj).encode()
        self.send_response(200); self.send_header('Content-Length', str(len(b))); self.end_headers(); self.wfile.write(b)
    def serve(self, body):
        u = urllib.parse.urlparse(self.path); parts = u.path.split('/')
        token, method = parts[1][3:], parts[2]
        if token != 'good': return self.reply({"ok": False, "error_code": 401})
        if method == 'getMe': return self.reply({"ok": True, "result": {"id": 1}})
        if method == 'getUpdates':
            off = int(urllib.parse.parse_qs(u.query).get('offset', ['0'])[0]); end = time.time() + 0.4
            while True:
                try: ups = [json.loads(l) for l in open(d + '/updates') if l.strip()]
                except FileNotFoundError: ups = []
                ups = [x for x in ups if x.get('seq', x['update_id']) >= off]
                if ups or time.time() > end: return self.reply({"ok": True, "result": ups})
                time.sleep(0.05)
        if method == 'sendMessage':
            f = urllib.parse.parse_qs(body.decode())
            with open(d + '/sent', 'a') as o:
                o.write(json.dumps({"chat_id": f.get('chat_id', [''])[0], "text": f.get('text', [''])[0]}) + '\n')
            return self.reply({"ok": True})
        self.reply({"ok": False})
    def do_GET(self): self.serve(b'')
    def do_POST(self): self.serve(self.rfile.read(int(self.headers.get('Content-Length', 0))))
s = HTTPServer(('127.0.0.1', 0), H)
open(d + '/port', 'w').write(str(s.server_address[1]))
s.serve_forever()
PY
setsid python3 "$T/api.py" "$T" 2>/dev/null & pids="$pids $!"
for i in $(seq 50); do [ -s "$T/port" ] && break; sleep 0.1; done
export TG_API=http://127.0.0.1:$(cat "$T/port") TG_CHAT=42

pass=0 fail=0
ok()   { if printf '%s' "$3" | grep -qF -- "$2"; then pass=$((pass+1)); echo "  ok   $1"; else fail=$((fail+1)); echo "  FAIL $1: expected '$2' in: [$3]"; fi; }
no()   { if printf '%s' "$3" | grep -qF -- "$2"; then fail=$((fail+1)); echo "  FAIL $1: did not expect '$2' in: [$3]"; else pass=$((pass+1)); echo "  ok   $1"; fi; }
okeq() { if [ "$2" = "$3" ]; then pass=$((pass+1)); echo "  ok   $1"; else fail=$((fail+1)); echo "  FAIL $1: expected '$2', got '$3'"; fi; }

n=0
phone() {   # phone CHAT TEXT: a message arrives from Telegram
    n=$((n+1)); python3 -c 'import sys, json; print(json.dumps({"update_id": int(sys.argv[1]), "message": {"chat": {"id": int(sys.argv[2])}, "text": sys.argv[3]}}))' "$n" "$1" "$2" >>"$T/updates"
}
sent()   { python3 -c 'import sys, json; [print(json.loads(l)["chat_id"] + "|" + json.loads(l)["text"]) for l in open(sys.argv[1])]' "$T/sent" 2>/dev/null; }
until_sent() { for i in $(seq 60); do sent | grep -qF -- "$1" && return 0; sleep 0.1; done; return 1; }   # wait for a text to reach the phone

echo "telegram bridge"
# a token Telegram refuses stops the bridge at once, with a message
out=$(TG_TOKEN=bad bash "$HERE/tg_bridge.sh" 2>&1); okeq "bad token: exit 2" 2 $?; ok "bad token: says so" "refused the token" "$out"
# chat-id lists who has written to the bot
phone 42 "hello fleet"
ok "chat-id: prints the chat" "42" "$(TG_TOKEN=good bash "$HERE/tg_bridge.sh" chat-id)"

IAC_FROM=old "$IAC" send "$IAC_ROOM" '*' -- "old broadcast"       # history from before the bridge existed
"$IAC" join "$IAC_ROOM" hub
TG_TOKEN=good setsid bash "$HERE/tg_bridge.sh" 2>"$T/bridge.err" & pids="$pids $!"

# phone -> board: the message reaches TARGET, sent by HUMAN
out=$("$IAC" recv "$IAC_ROOM" hub 5 2>&1); ok "phone -> board: delivered" "hello fleet" "$out"; ok "phone -> board: from the bridge's name" "from phone to hub" "$out"
# a chat that is not TG_CHAT is ignored
phone 666 "let me in"; phone 42 "second"
out=$("$IAC" recv "$IAC_ROOM" hub 5 2>/dev/null); okeq "a stranger's message is dropped, the next one arrives" "second" "$out"
# several lines and non-ASCII text arrive as sent
phone 42 $'line one\nline two: \xc3\xa9\xd1\x8f'
okeq "multi-line and non-ASCII text intact" $'line one\nline two: \xc3\xa9\xd1\x8f' "$("$IAC" recv "$IAC_ROOM" hub 5 2>/dev/null)"

# board -> phone: a message for HUMAN is sent to TG_CHAT, with its sender
IAC_FROM=hub "$IAC" send "$IAC_ROOM" phone -- "done: 42 files"
until_sent "done: 42 files"; ok "board -> phone: delivered to the chat, sender shown" "42|hub: done: 42 files" "$(sent)"
# a message that names its own sender in brackets is passed as it is
IAC_FROM=time "$IAC" send "$IAC_ROOM" phone -- "[time:call] Call the garage."
until_sent "Call the garage"; ok "a bracketed sender is not doubled" "42|[time:call] Call the garage." "$(sent)"
# a message longer than Telegram accepts goes out in pieces
cat "$T/sent" >>"$T/allsent"; : >"$T/sent"; head -c 9000 /dev/zero | tr '\0' x | IAC_FROM=hub "$IAC" send "$IAC_ROOM" phone
for i in $(seq 60); do [ "$(sent | wc -l)" -ge 3 ] && break; sleep 0.1; done
okeq "a 9000-character message: three pieces" 3 "$(sent | wc -l | tr -d ' ')"
okeq "no piece over 4096 characters" 0 "$(sent | awk -F'|' 'length($2) > 4096' | wc -l | tr -d ' ')"

# a scheduled task addressed to the phone reaches it with no agent involved
mkdir -p "$T/tasks"; printf 'when: hourly\nto: phone\n\nStand up and stretch.\n' >"$T/tasks/stretch.task"
IAC_TASKS=$T/tasks IAC_TIME_HOME=$T/state IAC_TIME_UNITS=$T/units TIME_SYSTEMCTL=true bash "$HERE/../time/time_bridge.sh" run stretch 2>/dev/null
until_sent "Stand up and stretch"; ok "scheduler -> phone" "[time:stretch] Stand up and stretch." "$(sent)"

# with TG_OFFLINE and nobody holding TARGET, the command answers the phone
for p in $pids; do :; done; kill -TERM -- "-$p" 2>/dev/null; sleep 0.3
cat "$T/sent" >>"$T/allsent"; : >"$T/sent"
TG_TOKEN=good TARGET=nobody TG_OFFLINE='echo "you said: $TG_MSG"' setsid bash "$HERE/tg_bridge.sh" 2>/dev/null & pids="$pids $!"
phone 42 "are you there"
until_sent "you said: are you there"; ok "offline command: its output is the reply" "42|you said: are you there" "$(sent)"
# a restarted bridge continues after the last message it handled
no "restart: earlier messages are not posted again" "hello fleet" "$(sent)"

# what was on the board before the bridge first ran never reached the phone
no "history is not sent to the phone" "old broadcast" "$(cat "$T/allsent")"

# an update whose id is not a number is dropped: bash would evaluate it
n=$((n+1)); cat >>"$T/updates" <<EOF
{"seq": $n, "update_id": "offset[\$(touch $T/pwned)]", "message": {"chat": {"id": 42}, "text": "x"}}
EOF
phone 42 "after the bad id"
until_sent "you said: after the bad id"; ok "a non-numeric update id is skipped, the next message is handled" "you said: after the bad id" "$(sent)"
okeq "the id was not evaluated" no "$([ -e "$T/pwned" ] && echo yes || echo no)"
# the token is not in the process list while the bridge waits
no "the token is not visible in ps" "botgood" "$(ps -eo args | grep '[c]url')"

echo "---- $pass passed, $fail failed"
[ "$fail" -eq 0 ]
