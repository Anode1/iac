#!/usr/bin/env bash
# mail_test.sh: end-to-end tests of mail_bridge.py against a local stand-in for
# a mail server (IMAP with IDLE, and SMTP), so both directions are exercised
# with no account and no network.
#
# Usage:  bash examples/mail_test.sh [path-to-iac]      (default ./iac)
# Exit:   0 all passed, 1 a test failed, 77 skipped (a tool this needs is absent)

IAC=${1:-./iac}
case $IAC in /*) ;; *) IAC=$(cd "$(dirname "$IAC")" && pwd)/$(basename "$IAC") ;; esac
HERE=$(cd "$(dirname "$0")" && pwd)
for tool in python3 setsid; do
    command -v "$tool" >/dev/null 2>&1 || { echo "SKIP mail bridge: no $tool"; exit 77; }
done

T=$(mktemp -d) || exit 1
pids=''
trap 'for p in $pids; do kill -TERM -- "-$p" 2>/dev/null; done; rm -rf "$T"' EXIT
mkdir "$T/inbox" "$T/seen" "$T/outbox"
export IAC IAC_ROOM=$T/room MAIL_CONF=$T/none

# The stand-in: password "good" is accepted. Mailbox: $T/inbox/<n>.eml, read
# marks in $T/seen/<n>, every mail accepted over SMTP lands in $T/outbox/<n>.eml.
cat >"$T/server.py" <<'PY'
import sys, os, re, time, base64, socketserver, threading
d = sys.argv[1]
def count(): return len(os.listdir(d + '/inbox'))
class Imap(socketserver.StreamRequestHandler):
    def put(self, s): self.wfile.write(s.encode() + b'\r\n'); self.wfile.flush()
    def handle(self):
        self.put('* OK ready'); known = 0
        for raw in self.rfile:
            line = raw.decode().strip(); tag, _, rest = line.partition(' '); up = rest.upper()
            if up.startswith('CAPABILITY'): self.put('* CAPABILITY IMAP4rev1 IDLE')
            elif up.startswith('LOGIN'):
                if 'good' not in rest: self.put(tag + ' NO bad password'); continue
            elif up.startswith('SELECT'): known = count(); self.put('* %d EXISTS' % known)
            elif up.startswith('UID SEARCH'):
                want = re.search(r'FROM "([^"]*)"', rest).group(1).lower(); hit = []; known = count()
                for n in range(1, known + 1):
                    head = open('%s/inbox/%d.eml' % (d, n), 'rb').read().split(b'\n\n')[0].decode(errors='replace').lower()
                    if not os.path.exists('%s/seen/%d' % (d, n)) and any(l.startswith('from:') and want in l for l in head.split('\n')): hit.append(str(n))
                self.put('* SEARCH ' + ' '.join(hit))
            elif up.startswith('UID FETCH'):
                n = rest.split()[2]; b = open('%s/inbox/%s.eml' % (d, n), 'rb').read()
                self.wfile.write(('* %s FETCH (UID %s BODY[] {%d}\r\n' % (n, n, len(b))).encode() + b + b')\r\n')
            elif up.startswith('UID STORE'): open('%s/seen/%s' % (d, rest.split()[2]), 'w').close()
            elif up.startswith('IDLE'):
                self.put('+ idling'); self.connection.setblocking(False); got = b''
                while b'DONE' not in got:
                    if count() > known: known = count(); self.put('* %d EXISTS' % known)
                    try:
                        chunk = self.connection.recv(64)
                        if not chunk: return
                        got += chunk
                    except BlockingIOError: time.sleep(0.05)
                self.connection.setblocking(True)
            elif up.startswith('LOGOUT'): self.put('* BYE'); self.put(tag + ' OK'); return
            self.put(tag + ' OK done')
class Smtp(socketserver.StreamRequestHandler):
    lock = threading.Lock()
    def put(self, s): self.wfile.write(s.encode() + b'\r\n'); self.wfile.flush()
    def handle(self):
        self.put('220 mock')
        for raw in self.rfile:
            up = raw.decode().strip().upper()
            if up.startswith('EHLO'): self.put('250-mock'); self.put('250 AUTH PLAIN')
            elif up.startswith('AUTH'):
                ok = b'good' in base64.b64decode(raw.split()[2]); self.put('235 ok' if ok else '535 bad password')
            elif up.startswith('DATA'):
                self.put('354 go'); body = b''
                while not body.endswith(b'\r\n.\r\n'): body += self.rfile.readline()
                with Smtp.lock:
                    n = len(os.listdir(d + '/outbox')) + 1
                    open(d + '/out.tmp', 'wb').write(body[:-5]); os.rename(d + '/out.tmp', '%s/outbox/%d.eml' % (d, n))
                self.put('250 ok')
            elif up.startswith('QUIT'): self.put('221 bye'); return
            else: self.put('250 ok')
socketserver.ThreadingTCPServer.daemon_threads = True
a = socketserver.ThreadingTCPServer(('127.0.0.1', 0), Imap); b = socketserver.ThreadingTCPServer(('127.0.0.1', 0), Smtp)
threading.Thread(target=b.serve_forever, daemon=True).start()
open(d + '/ports', 'w').write('%d %d\n' % (a.server_address[1], b.server_address[1]))
a.serve_forever()
PY
setsid python3 "$T/server.py" "$T" 2>"$T/server.err" & pids="$pids $!"
for i in $(seq 50); do [ -s "$T/ports" ] && break; sleep 0.1; done
read -r iport sport <"$T/ports"
export MAIL_IMAP=imap://127.0.0.1:$iport MAIL_SMTP=smtp://127.0.0.1:$sport
export MAIL_USER=bot@example.org MAIL_ME=me@example.org MAIL_AUTH=mx.example.org

pass=0 fail=0
ok()   { if printf '%s' "$3" | grep -qF -- "$2"; then pass=$((pass+1)); echo "  ok   $1"; else fail=$((fail+1)); echo "  FAIL $1: expected '$2' in: [$3]"; fi; }
no()   { if printf '%s' "$3" | grep -qF -- "$2"; then fail=$((fail+1)); echo "  FAIL $1: did not expect '$2' in: [$3]"; else pass=$((pass+1)); echo "  ok   $1"; fi; }
okeq() { if [ "$2" = "$3" ]; then pass=$((pass+1)); echo "  ok   $1"; else fail=$((fail+1)); echo "  FAIL $1: expected '$2', got '$3'"; fi; }

n=0
letter() {  # letter FROM SUBJECT BODY [html]: a mail arrives. The receiving server vouches for it unless
            # $FORGED. $AR, $TO, $DATE, $MID replace that header's value; $EXTRA is raw header lines put first.
    n=$((n+1)); python3 - "$T" "$n" "$@" <<'PY'
import sys, os, email.utils
from email.message import Message
d, n, frm, subj, body = sys.argv[1:6]
e = os.environ.get
m = Message()
m['Authentication-Results'] = e('AR') or 'mx.example.org; spf=pass smtp.mailfrom=example.org; dmarc=%s (p=NONE) header.from=example.org' % ('fail' if e('FORGED') else 'pass')
m['From'], m['To'], m['Subject'] = frm, e('TO') or 'Bot <bot@example.org>', subj
m['Date'] = e('DATE') or email.utils.formatdate()
m['Message-ID'] = e('MID') or '<%s.%d@test>' % (n, os.getpid())
m.set_type('text/html' if sys.argv[6:] == ['html'] else 'text/plain')
m.set_payload(body, 'utf-8')
open(d + '/in.tmp', 'wb').write(e('EXTRA', '').encode() + bytes(m)); os.rename(d + '/in.tmp', '%s/inbox/%s.eml' % (d, n))
PY
}
sent() {    # one line per mail the bridge sent: "to|subject|body", newlines in the body shown as \n
    python3 - "$T/outbox" <<'PY'
import sys, os, email, email.policy
d = sys.argv[1]
for f in sorted(os.listdir(d), key=lambda x: int(x.split('.')[0])):
    m = email.message_from_bytes(open(d + '/' + f, 'rb').read(), policy=email.policy.default)
    print('%s|%s|%s' % (m['To'], m['Subject'], m.get_content().replace('\r', '').strip().replace('\n', '\\n')))
PY
}
until_sent() { for i in $(seq 60); do sent | grep -qF -- "$1" && return 0; sleep 0.1; done; return 1; }
bridge=$HERE/mail_bridge.py

echo "mail bridge"
# a password the server refuses stops the bridge at once, with a message
out=$(MAIL_PASS=bad python3 "$bridge" 2>&1); okeq "bad password: exit 2" 2 $?; ok "bad password: says so" "refused the login" "$out"
export MAIL_PASS=good
# check logs in both ways and mails one line
ok "check: reports" "sent one mail to me@example.org" "$(python3 "$bridge" check 2>&1)"
ok "check: the mail arrived" "me@example.org|iac mail bridge: check|" "$(sent)"
# a wrong argument prints the usage
out=$(python3 "$bridge" bogus 2>&1); okeq "unknown argument: exit 1" 1 $?; ok "unknown argument: usage" "usage:" "$out"

# a server whose certificate cannot be verified never sees the password
if command -v openssl >/dev/null 2>&1; then
    openssl req -x509 -newkey rsa:2048 -nodes -days 1 -subj /CN=not-the-mail-server -keyout "$T/key" -out "$T/cert" 2>/dev/null
    cat >"$T/tls.py" <<'PY'
import sys, ssl, socket
d = sys.argv[1]
c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); c.load_cert_chain(d + '/cert', d + '/key')
s = socket.socket(); s.bind(('127.0.0.1', 0)); s.listen(5); open(d + '/tlsport', 'w').write(str(s.getsockname()[1]))
while True:
    k, _ = s.accept()
    try:
        t = c.wrap_socket(k, server_side=True); t.sendall(b'* OK ready\r\n'); open(d + '/tls.got', 'ab').write(t.recv(4096))
    except Exception: pass
PY
    setsid python3 "$T/tls.py" "$T" 2>/dev/null & pids="$pids $!"
    for i in $(seq 50); do [ -s "$T/tlsport" ] && break; sleep 0.1; done
    out=$(MAIL_IMAP=imaps://127.0.0.1:$(cat "$T/tlsport") python3 "$bridge" check 2>&1); okeq "unverifiable certificate: refused" 1 $?
    ok "unverifiable certificate: says so" "certificate verify failed" "$out"
    okeq "unverifiable certificate: nothing was sent to that server" no "$([ -s "$T/tls.got" ] && echo yes || echo no)"
fi
# an unencrypted connection to another machine is refused before any byte is sent
out=$(MAIL_IMAP=imap://192.0.2.1 python3 "$bridge" check 2>&1); ok "imap:// to another machine: refused" "unencrypted" "$out"
# a settings file others can read is refused
printf 'MAIL_PASS=good\n' >"$T/open.conf"; chmod 644 "$T/open.conf"
out=$(MAIL_CONF=$T/open.conf python3 "$bridge" check 2>&1); okeq "readable settings file: refused" 1 $?; ok "readable settings file: says chmod" "chmod 600" "$out"

IAC_FROM=old "$IAC" send "$IAC_ROOM" '*' -- "old broadcast"       # history from before the bridge existed
"$IAC" join "$IAC_ROOM" hub
letter 'Me <me@example.org>' "hello fleet" "Count the files."        # waiting before the bridge starts
setsid python3 "$bridge" 2>"$T/bridge.err" & pids="$pids $!"

# mail -> board: a new mail arrives as subject and body, sent by HUMAN
out=$("$IAC" recv "$IAC_ROOM" hub 5 2>&1); ok "mail -> board: subject and body" $'hello fleet\nCount the files.' "$out"; ok "mail -> board: from the bridge's name" "from mail to hub" "$out"
# a mail that arrives while the bridge sleeps in IDLE wakes it; a subject alone is the message
letter me@example.org "status?" ""
okeq "a mail during IDLE wakes the bridge; subject alone is the message" "status?" "$("$IAC" recv "$IAC_ROOM" hub 5 2>/dev/null)"
# other senders are ignored, including an address that only contains yours
letter stranger@example.net "let me in" "x"; letter xme@example.org "me too" "x"; letter me@example.org "third" ""
okeq "strangers are dropped, the next mail arrives" "third" "$("$IAC" recv "$IAC_ROOM" hub 5 2>/dev/null)"
# your address on a mail the receiving server did not vouch for is a forgery
FORGED=1 letter me@example.org "rm -rf" "x"; letter me@example.org "fourth" ""
okeq "a forged sender is dropped, the next mail arrives" "fourth" "$("$IAC" recv "$IAC_ROOM" hub 5 2>/dev/null)"
ok "the forgery is reported" "ignored mail 6: mx.example.org does not say dmarc=pass for the sender's domain" "$(cat "$T/bridge.err")"
okeq "the forgery stays unread in the mailbox" no "$([ -e "$T/seen/6" ] && echo yes || echo no)"
# forgeries a text search of the verdict would accept: each is dropped, and the mail after them arrives
AR='mx.example.org; spf=pass (domain of dmarc=pass@evil.example) smtp.mailfrom="dmarc=pass@evil.example"; dmarc=fail (dmarc=pass) header.from=example.org' \
    letter me@example.org "forged: the words in a comment" x
AR='mx.example.org; dmarc=pass header.from=evil.example' letter 'me@example.org <attacker@evil.example>' "forged: another domain passed" x
AR='mx.example.org; dmarc=pass header.from=evil.example' letter me@example.org "forged: verdict for another domain" x
AR='evil.example; dmarc=pass header.from=example.org' letter me@example.org "forged: verdict signed by someone else" x
EXTRA=$'From: me@example.org\n' letter attacker@evil.example "forged: two From headers" x
letter 'me@example.org, attacker@evil.example' "forged: two senders" x
# a real mail of yours that was written to someone else, or long ago, or is delivered a second time, is not a command
TO=friend@example.net letter me@example.org "replay: not addressed to the bridge" x
DATE='Mon, 02 Nov 2026 10:00:00 +0000' letter me@example.org "replay: an old mail" x
MID='<once@test>' letter me@example.org "once" ""; MID='<once@test>' letter me@example.org "once" ""
# an automatic reply is not obeyed, so a vacation responder cannot loop with an agent
EXTRA=$'Auto-Submitted: auto-replied\n' letter me@example.org "Out of office" x
# a mail the parser chokes on is skipped: it does not stop the bridge
letter '=?utf-8?q?x=0A?= <me@example.org.evil.example>' "poison" x
python3 -c 'import sys; sys.stdout.write("From: me@example.org" + "(" * 3000 + "\n\nx\n")' >"$T/in.tmp"; n=$((n+1)); mv "$T/in.tmp" "$T/inbox/$n.eml"
letter me@example.org "after the attacks" ""
out=$("$IAC" recv "$IAC_ROOM" hub 5 2>/dev/null; echo /; "$IAC" recv "$IAC_ROOM" hub 5 2>/dev/null; echo /; "$IAC" recv "$IAC_ROOM" hub 1 2>/dev/null)
okeq "twelve forged, replayed, automatic or malformed mails are dropped; the two real ones arrive, once each" $'once/\nafter the attacks/' "$(printf '%s' "$out" | tr -d '\n' | sed 's|/|/\n|g')"
okeq "the bridge names each refusal" 14 "$(grep -c 'ignored mail' "$T/bridge.err")"
# a reply carries only what you wrote: no subject, no quoted mail, no signature
letter me@example.org "Re: hub: done: 42 files" $'Good, now the tests.\nAnd lint.\n\nOn Wed, Dec 9, 2026 at 10:00 AM Bot <bot@example.org>\nwrote:\n\n> done: 42 files\n> second line\n'
okeq "a reply: only the new text" $'Good, now the tests.\nAnd lint.' "$("$IAC" recv "$IAC_ROOM" hub 5 2>/dev/null)"
letter me@example.org "Re: x" $'yes\n\n-- \nSent from my phone\n'
okeq "a signature is cut" "yes" "$("$IAC" recv "$IAC_ROOM" hub 5 2>/dev/null)"
# several lines and non-ASCII text arrive as sent
letter me@example.org "Re: x" $'line one\nline two: \xc3\xa9\xd1\x8f'
okeq "multi-line and non-ASCII text intact" $'line one\nline two: \xc3\xa9\xd1\x8f' "$("$IAC" recv "$IAC_ROOM" hub 5 2>/dev/null)"
# a mail with only an HTML part is read as text
letter me@example.org "Re: x" "<div>a &amp; b</div><div>c<br>d</div>" html
okeq "an HTML-only mail is read as text" $'a & b\nc\nd' "$("$IAC" recv "$IAC_ROOM" hub 5 2>/dev/null)"

# board -> mail: a message for HUMAN is mailed to MAIL_ME, sender in the subject
IAC_FROM=hub "$IAC" send "$IAC_ROOM" mail -- $'done: 42 files\nall green'
until_sent "all green"; ok "board -> mail: to you, sender in the subject, whole text in the body" 'me@example.org|hub: done: 42 files|done: 42 files\nall green' "$(sent)"
# a message that names its own sender in brackets is passed as it is
IAC_FROM=time "$IAC" send "$IAC_ROOM" mail -- "[time:call] Call the bank."
until_sent "Call the bank"; ok "a bracketed sender is not doubled" "me@example.org|[time:call] Call the bank.|" "$(sent)"
# the bridge's own mail, landing in the mailbox it reads, is not obeyed
cp "$T/outbox/2.eml" "$T/in.tmp"; sed -i 's/^From: .*/From: me@example.org/; 1i Authentication-Results: mx.example.org; dmarc=pass' "$T/in.tmp"
n=$((n+1)); mv "$T/in.tmp" "$T/inbox/$n.eml"; letter me@example.org "fifth" ""
okeq "the bridge's own mail is not posted back" "fifth" "$("$IAC" recv "$IAC_ROOM" hub 5 2>/dev/null)"

# the scheduler mails a task's result through the bridge, with no other mailer
mkdir -p "$T/tasks"; printf 'when: hourly\nto: nobody\noffline: echo disk 81%% full\nmail: boss@example.org\n\nCheck the disk.\n' >"$T/tasks/disk.task"
IAC_TASKS=$T/tasks IAC_TIME_HOME=$T/state IAC_TIME_UNITS=$T/units TIME_SYSTEMCTL=true TIME_MAILER="python3 $bridge" \
    bash "$HERE/../time/time_bridge.sh" run disk >/dev/null 2>&1
until_sent "disk 81% full"; ok "scheduler --mail through the bridge" "boss@example.org|[time:disk] done|" "$(sent)"; ok "the result is the body" "disk 81% full" "$(sent)"

# with MAIL_OFFLINE and nobody holding TARGET, the command answers by mail
for p in $pids; do :; done; kill -TERM -- "-$p" 2>/dev/null; sleep 0.3
before=$(sent | wc -l)
TARGET=nobody MAIL_OFFLINE='echo "you said: $MAIL_MSG"' setsid python3 "$bridge" 2>/dev/null & pids="$pids $!"
letter me@example.org "are you there" ""
until_sent "you said: are you there"; ok "offline command: its output is the reply" "me@example.org|you said: are you there|" "$(sent)"
# a restarted bridge does not handle again what the last run marked read
okeq "restart: earlier mails are not handled again" $((before + 1)) "$(sent | wc -l | tr -d ' ')"

# what was on the board before the bridge first ran is never mailed
no "history is not mailed" "old broadcast" "$(sent)"
# MAIL_MAX bounds the mails per hour: the rest wait in the log
for p in $pids; do :; done; kill -TERM -- "-$p" 2>/dev/null; sleep 0.3; before=$(sent | wc -l)
MAIL_MAX=2 setsid python3 "$bridge" 2>"$T/max.err" & pids="$pids $!"
for i in 1 2 3 4; do IAC_FROM=hub "$IAC" send "$IAC_ROOM" mail -- "flood $i"; done
until_sent "flood 2"; sleep 1.5
okeq "MAIL_MAX=2: two of four messages mailed" $((before + 2)) "$(sent | wc -l | tr -d ' ')"
ok "MAIL_MAX: says the rest wait" "the rest wait in the log" "$(cat "$T/max.err")"
okeq "MAIL_MAX: the others are still on the board" "flood 3" "$("$IAC" drain "$IAC_ROOM" mail 2>/dev/null | head -1)"

# the service script writes a unit that starts the bridge with the built iac, and takes it out again
printf '#!/bin/sh\necho "$*" >>"%s/sc.log"\n' "$T" >"$T/systemctl"; chmod +x "$T/systemctl"
svc() { XDG_CONFIG_HOME=$T/cfg IAC_UNITS=$T/units IAC_SYSTEMCTL=$T/systemctl sh "$HERE/../scripts/service.sh" "$@" 2>&1; }
out=$(svc mail); okeq "service: refused without the settings file" 1 $?; ok "service: names the file" "$T/cfg/iac/mail first" "$out"
mkdir -p "$T/cfg/iac"; : >"$T/cfg/iac/mail"
out=$(svc mail); okeq "service: installed" 0 $?
unit=$(cat "$T/units/iac-mail.service" 2>/dev/null)
ok "service: runs the bridge" "ExecStart=\"$bridge\"" "$unit"; ok "service: with the built iac" "\"IAC=$IAC\"" "$unit"
ok "service: restarts it" "Restart=always" "$unit"; ok "service: starts at login" "WantedBy=default.target" "$unit"
ok "service: enabled" "enable iac-mail.service" "$(cat "$T/sc.log")"; ok "service: started" "restart iac-mail.service" "$(cat "$T/sc.log")"
# a quote or a percent sign in PATH or in the checkout's path stays inside its quoted string
out=$(PATH="$PATH:/x\"y%z" svc mail); ok "service: PATH is escaped for systemd" '/x\"y%%z"' "$(cat "$T/units/iac-mail.service")"
svc mail remove >/dev/null; okeq "service remove: the unit is gone" no "$([ -e "$T/units/iac-mail.service" ] && echo yes || echo no)"
ok "service remove: stopped and disabled" "disable --now iac-mail.service" "$(cat "$T/sc.log")"
out=$(svc bogus); okeq "service: unknown bridge is an error" 1 $?

echo "---- $pass passed, $fail failed"
[ "$fail" -eq 0 ]
