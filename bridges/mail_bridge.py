#!/usr/bin/env python3
"""mail_bridge.py: relay one mailbox <-> one iac name (a reference bridge).

It makes YOU a name on the board, reachable by email: a mail from your address
is posted to the board as that name, and any board message addressed to that
name is mailed to you. Reply to such a mail and the reply goes to the board.

  your mail client  <->  mailbox (IMAP, SMTP)  <->  mail_bridge.py  <->  iac board  <->  agents

Deps: python3 (standard library only). Needs no public endpoint. The wait for
mail is IMAP IDLE: the server pushes, the bridge sleeps in the kernel.

Set up, once:
  1. Pick the mailbox the bridge logs in to. A separate one is safer than your
     own: the bridge holds its password. For Gmail, create an app password.
  2. Put the settings in ~/.config/iac/mail (chmod 600), one per line:
       MAIL_USER=<the mailbox address>
       MAIL_PASS=<its password or app password>
       MAIL_ME=<your own address>
       IAC_ROOM=/path/to/room
  3. bridges/mail_bridge.py check       # logs in both ways, mails you one line
  4. bridges/mail_bridge.py             # runs until stopped

Settings (environment, or that file; the environment wins):
  MAIL_USER     the mailbox the bridge logs in to, and the From of what it sends
  MAIL_PASS     its password
  MAIL_ME       your address: the ONLY sender obeyed and the only one written to
  MAIL_IMAP     default imaps://imap.gmail.com:993
  MAIL_SMTP     default smtps://smtp.gmail.com:465   (smtp:// must offer STARTTLS)
                Certificates are verified. An unencrypted connection is made
                only to this machine (127.0.0.1), which is what the tests use.
  MAIL_AUTH     the name the receiving server signs its verdict with, in the
                Authentication-Results header it adds (default: mx.google.com).
                "none" turns the sender test off: do that only for a mailbox
                strangers cannot write to.
  IAC_ROOM      the board directory
  HUMAN         the name this bridge holds on the board (default: mail)
  TARGET        where your mails go (default: hub)
  MAIL_OFFLINE  optional command run when TARGET is not online, with your text in
                $MAIL_MSG; what it prints is mailed back to you, e.g.
                  MAIL_OFFLINE='printf %s "$MAIL_MSG" | claude -p --allowedTools Read'
                (on stdin, so a mail that starts with "-" is not read as an
                option). Whoever passes the sender test can then run that agent:
                grant it only what you would let an email do. Stopped after
                30 minutes.
  MAIL_MAX      the most board messages mailed in one hour (default: 30); the
                rest wait in the log and follow as the hour moves on
  IAC           the iac binary (default: iac)

Which mail is obeyed (anything else stays unread, and is named on stderr):
  - one From header, holding MAIL_ME and nothing else;
  - the first Authentication-Results header is signed MAIL_AUTH and says
    dmarc=pass for MAIL_ME's domain (a From line alone is trivial to forge);
  - MAIL_USER is among the recipients, the Date is within a day, and the
    Message-ID was not handled before: a copy of a mail you once wrote to
    someone else, sent on to the bridge, is not a command;
  - it is not an automatic reply, and it is under 1 MiB.

What becomes the board message: the text you wrote, without the quoted mail
under a reply. A new mail contributes its subject as the first line; a reply
("Re: ...") contributes the body only. A handled mail is marked read, and only
unread mail is looked at, so a restart posts nothing twice. A name new to the
board starts at the end of the log: what was posted before the bridge first
ran is not mailed.

As the scheduler's mailer (results of tasks with --mail), no msmtp needed:
  TIME_MAILER=/path/to/mail_bridge.py     # called as: -s <subject> <address> < text
"""
import collections
import email
import email.policy
import email.utils
import html
import html.parser
import ipaddress
import imaplib
import os
import re
import select
import signal
import smtplib
import ssl
import stat
import subprocess
import sys
import threading
import time
from email.message import EmailMessage
from urllib.parse import urlsplit

KEYS = "MAIL_USER MAIL_PASS MAIL_ME MAIL_IMAP MAIL_SMTP MAIL_AUTH MAIL_MAX IAC_ROOM HUMAN TARGET MAIL_OFFLINE IAC".split()
CONF = os.environ.get("MAIL_CONF") or os.path.join(
    os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config"), "iac", "mail")
IDLE_S = 1200                               # servers drop an IDLE near 30 minutes: renew before that
SEND_WAITS = (0, 10, 60, 300, 900)          # wait (s), try to send, stop when it works: Wi-Fi is late after sleep


def settings():
    """KEY=value lines of CONF; a value already in the environment wins."""
    s = {}
    try:
        for line in open(CONF):
            k, eq, v = line.rstrip("\n").partition("=")
            if eq and k in KEYS:
                s[k] = v
    except OSError:
        pass
    s.update({k: os.environ[k] for k in KEYS if os.environ.get(k)})
    return s


S = settings()
IAC = S.get("IAC", "iac")
HUMAN = S.get("HUMAN", "mail")
TARGET = S.get("TARGET", "hub")
AUTH = S.get("MAIL_AUTH", "mx.google.com")
TLS = ssl.create_default_context()       # verifies the certificate and the host name
MAX_MAIL = 1 << 20                      # a larger mail is not looked at
OFFLINE_S = 1800


def need(key, what):
    if not S.get(key):
        sys.exit("mail-bridge: set %s (%s), in the environment or in %s" % (key, what, CONF))
    return S[key]


def plain(text):
    """One line with no control characters, for a log line or a Subject."""
    return "".join(c if c.isprintable() else " " for c in " ".join(str(text).split()))


def log(text):
    print("[mail-bridge] " + plain(text), file=sys.stderr, flush=True)


def local(host):
    try:
        return host == "localhost" or ipaddress.ip_address(host or "").is_loopback
    except ValueError:
        return False


def smtp_send(to, subject, body):
    u = urlsplit(S.get("MAIL_SMTP", "smtps://smtp.gmail.com:465"))
    m = EmailMessage()
    m["From"], m["To"] = S["MAIL_USER"], to
    m["Subject"] = plain(subject)[:120] or "(no subject)"
    m["Date"] = email.utils.formatdate(localtime=True)
    m["Message-ID"] = email.utils.make_msgid()
    m["X-Iac-Bridge"] = HUMAN               # the bridge never obeys its own mail
    m["Auto-Submitted"] = "auto-generated"  # and an auto-responder does not answer it
    m.set_content(body)
    if u.scheme == "smtps":
        s = smtplib.SMTP_SSL(u.hostname, u.port or 465, timeout=60, context=TLS)
    else:
        s = smtplib.SMTP(u.hostname, u.port or 587, timeout=60)
        s.ehlo()
        if s.has_extn("starttls"):
            s.starttls(context=TLS)
            s.ehlo()
        elif not local(u.hostname):         # never the password over an open connection
            s.close()
            raise smtplib.SMTPException("%s offers no STARTTLS" % u.hostname)
    with s:
        s.login(S["MAIL_USER"], S["MAIL_PASS"])
        s.send_message(m)


def mail_me(text, sender=""):
    """One board message -> one mail to MAIL_ME. Tried for 21 minutes, then it is reported lost."""
    first = text.strip().split("\n", 1)[0]
    subject = first if text.startswith("[") or not sender else "%s: %s" % (sender, first)
    for wait in SEND_WAITS:
        time.sleep(wait)
        try:
            return smtp_send(S["MAIL_ME"], subject, text + "\n")
        except (smtplib.SMTPException, OSError) as e:
            log("could not send mail (%s)" % e)
    log("gave up on a message for %s: %s" % (S["MAIL_ME"], first[:60]))


def imap_open():
    u = urlsplit(S.get("MAIL_IMAP", "imaps://imap.gmail.com:993"))
    if u.scheme == "imaps":
        m = imaplib.IMAP4_SSL(u.hostname, u.port or 993, ssl_context=TLS, timeout=60)
    elif not local(u.hostname):
        raise OSError("imap:// is unencrypted: use imaps://")
    else:
        m = imaplib.IMAP4(u.hostname, u.port or 143, timeout=60)
    m.login(S["MAIL_USER"], S["MAIL_PASS"])
    m.select("INBOX")
    m.sock.settimeout(None)
    return m


def idle(m, seconds):
    """Sleep until the server announces new mail, or for `seconds`. One select(2)."""
    tag = m._new_tag()
    m.send(tag + b" IDLE\r\n")
    sock, buf, end, done = m.sock, b"", time.monotonic() + seconds, False
    while True:
        while b"\n" not in buf:
            left = 60 if done else max(end - time.monotonic(), 0)
            if not (getattr(sock, "pending", int)() or select.select([sock], [], [], left)[0]):
                if done:
                    raise m.abort("no answer to DONE")
                m.send(b"DONE\r\n")
                done = True
                continue
            chunk = sock.recv(4096)
            if not chunk:
                raise m.abort("the server closed the connection")
            buf += chunk
            if len(buf) > 65536:
                raise m.abort("an endless line from the server")
        line, buf = buf.split(b"\n", 1)
        line = line.strip()
        if line.startswith(tag):
            if not line.startswith(tag + b" OK"):
                raise m.error("the server refused IDLE: %s" % line.decode(errors="replace"))
            return
        if not done and line.endswith((b"EXISTS", b"RECENT")):
            m.send(b"DONE\r\n")
            done = True


def verdict(header):
    """The receiving server's verdict: (who signed it, the domain it says passed DMARC or '')."""
    text = re.sub(r'"[^"]*"', '""', header)
    while True:                             # comments hold text the sender chose: drop them
        cut = re.sub(r"\([^()]*\)", " ", text)
        if cut == text:
            break
        text = cut
    parts = [p.split() for p in text.split(";")]
    signer = parts[0][0].lower() if parts and parts[0] else ""
    for words in parts[1:]:
        if words and words[0].lower() == "dmarc=pass":
            return signer, next((w[12:].lower() for w in words if w.lower().startswith("header.from=")), "")
    return signer, ""


def refusal(raw, msg, handled):
    """Why this mail is not obeyed, or '' when it is yours."""
    me, user = S["MAIL_ME"].lower(), S["MAIL_USER"].lower()
    if len(raw.split(b"\r\n\r\n", 1)[0].split(b"\n\n", 1)[0]) > 65536:
        return "its headers are over 64 KiB"
    senders = msg.get_all("From") or []
    value = " ".join(str(senders[0]).split()) if len(senders) == 1 else ""
    shape = re.fullmatch(r'(?:"[^"<>()]*"|[^"<>()@,;:\[\]\\]*)\s*<([^<>()\s,;]+)>|([^<>()\s,;:"]+)', value)
    if not shape or (shape.group(1) or shape.group(2)).lower() != me:
        return "the sender is not MAIL_ME alone"
    if msg.get("X-Iac-Bridge"):
        return "it is the bridge's own mail"
    if str(msg.get("Auto-Submitted", "no")).strip().lower() != "no" or msg.get("X-Autoreply") \
            or str(msg.get("Precedence", "")).strip().lower() in ("bulk", "junk", "list"):
        return "it is an automatic reply"
    if AUTH != "none":
        signer, domain = verdict(str((msg.get_all("Authentication-Results") or [""])[0]))
        if signer != AUTH.lower():
            return "no verdict signed %s (MAIL_AUTH): the sender may be forged" % AUTH
        if domain != me.rsplit("@", 1)[1]:
            return "%s does not say dmarc=pass for the sender's domain: a forged sender" % AUTH
    to = [a.lower() for _, a in email.utils.getaddresses([str(h) for h in (msg.get_all("To") or []) + (msg.get_all("Cc") or [])])]
    if user not in to:
        return "it is not addressed to MAIL_USER"
    try:
        age = time.time() - email.utils.mktime_tz(email.utils.parsedate_tz(str(msg.get("Date", ""))))
    except (TypeError, ValueError, OverflowError):
        return "it has no readable Date"
    if not -3600 < age < 86400:
        return "its Date is not within the last day"
    mid = plain(msg.get("Message-ID", ""))
    if not mid or mid in handled:
        return "its Message-ID is missing or was handled before"
    return ""


class Text(html.parser.HTMLParser):
    """The text of an HTML mail, a line break after each block."""
    def __init__(self):
        super().__init__()
        self.out = []

    def handle_data(self, data):
        self.out.append(data)

    def handle_starttag(self, tag, attrs):
        if tag == "br":
            self.out.append("\n")

    def handle_endtag(self, tag):
        if tag in ("p", "div", "tr", "li"):
            self.out.append("\n")


def fresh(text):
    """The text the sender wrote: no quoted mail under a reply, no signature."""
    out = []
    for line in text.replace("\r\n", "\n").split("\n"):
        if line.startswith(">") or line == "-- ":
            break
        out.append(line.rstrip())
    while out and not out[-1]:
        out.pop()
    if out and out[-1].endswith("wrote:"):  # "On <date>, <name> wrote:", wrapped over up to three lines
        k = len(out) - 1
        while k > max(len(out) - 3, 0) and not out[k].startswith("On "):
            k -= 1
        del out[k if out[k].startswith("On ") else len(out) - 1:]
    return "\n".join(out).strip()


def message_of(msg):
    part = msg.get_body(preferencelist=("plain", "html"))
    body = part.get_content() if part else ""
    if part and part.get_content_subtype() == "html":
        t = Text()
        t.feed(body)
        body = "".join(t.out)
    body = fresh(body)
    subject = " ".join(str(msg.get("Subject", "")).split())
    if re.match(r"(?i)(re|fwd?):", subject):
        return body
    return (subject + "\n" + body).strip()


def online(name):
    who = subprocess.run([IAC, "who", S["IAC_ROOM"]], capture_output=True, text=True).stdout
    return any(l.split()[:2] == [name, "online"] for l in who.splitlines())


def deliver(text):
    if S.get("MAIL_OFFLINE") and not online(TARGET):
        env = {k: v for k, v in os.environ.items() if k != "MAIL_PASS"}
        try:
            r = subprocess.run(["bash", "-c", S["MAIL_OFFLINE"]], env=dict(env, MAIL_MSG=text, IAC_ROOM=S["IAC_ROOM"]),
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", timeout=OFFLINE_S)
            out, bad = r.stdout.strip() or "(no output)", r.returncode != 0
        except subprocess.TimeoutExpired:
            out, bad = "stopped after %d minutes" % (OFFLINE_S // 60), True
        mail_me("FAILED: " + out if bad else out)
    elif subprocess.run([IAC, "send", S["IAC_ROOM"], TARGET], input=text.encode(),
                        env=dict(os.environ, IAC_FROM=HUMAN)).returncode != 0:
        mail_me("could not post to the board")


def handled_ids(add=None):
    """Message-IDs already obeyed, kept in the room: the last 1000."""
    path = os.path.join(S["IAC_ROOM"], "mail.%s.seen" % HUMAN)
    try:
        ids = open(path).read().split("\n")[-1000:]
    except OSError:
        ids = []
    if add:
        with open(path + ".tmp", "w") as f:
            f.write("\n".join([i for i in ids if i] + [add]))
        os.replace(path + ".tmp", path)
    return set(ids)


def collect(m, refused):
    """Post every unread mail from MAIL_ME to the board, then mark it read."""
    data = m.uid("search", None, "UNSEEN", "FROM", '"%s"' % S["MAIL_ME"], "SMALLER", str(MAX_MAIL))[1]
    for uid in (data[0] or b"").split():
        if uid in refused:
            continue
        got = m.uid("fetch", uid, "(BODY.PEEK[])")[1]
        if not got or not isinstance(got[0], tuple):
            continue
        try:                                # no mail, however malformed, may stop the bridge
            msg = email.message_from_bytes(got[0][1], policy=email.policy.default)
            why = refusal(got[0][1], msg, handled_ids())
            text = "" if why else message_of(msg)
        except Exception as e:
            why = "it cannot be read (%s)" % type(e).__name__
        if why:                             # left unread in the mailbox, where you can see it
            refused.add(uid)
            log("ignored mail %s: %s" % (uid.decode(), why))
            continue
        handled_ids(plain(msg.get("Message-ID", "")))
        if text:
            deliver(text)
        m.uid("store", uid, "+FLAGS", "(\\Seen)")


child = None


def egress():
    """Board -> mail. Block on the board (a real wakeup) and mail each message for HUMAN."""
    global child
    most, sent = int(S.get("MAIL_MAX", 30)), collections.deque()
    while True:
        while sent and time.monotonic() - sent[0] > 3600:
            sent.popleft()
        if len(sent) >= most:               # a flood on the board must not become a flood of mail
            log("%d messages mailed in an hour (MAIL_MAX): the rest wait in the log" % most)
            time.sleep(sent[0] + 3600 - time.monotonic())
            continue
        child = subprocess.Popen([IAC, "recv", S["IAC_ROOM"], HUMAN, "3600"],
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        out, err = child.communicate()
        if child.returncode == 0:
            sent.append(time.monotonic())
            sender = re.search(r"^iac: from (\S+) ", err.decode(errors="replace"), re.M)
            mail_me(out.decode(errors="replace").rstrip("\n"), sender.group(1) if sender else "")
        elif child.returncode != 1:         # an error, not a timeout: do not spin on it
            time.sleep(5)


def stop(*_):
    if child and child.poll() is None:
        child.terminate()
    os._exit(0)


def main():
    argv = sys.argv[1:]
    if argv[:1] == ["-s"] and len(argv) == 3:           # the scheduler's mailer
        need("MAIL_USER", "the mailbox address"), need("MAIL_PASS", "its password")
        try:
            smtp_send(argv[2], argv[1], sys.stdin.read())
        except (smtplib.SMTPException, OSError) as e:
            sys.exit("mail-bridge: could not send mail (%s)" % e)
        return
    if argv and argv != ["check"]:
        sys.exit("usage: mail_bridge.py [check]   |   mail_bridge.py -s <subject> <address> < text")
    try:
        if stat.S_IMODE(os.stat(CONF).st_mode) & 0o077:
            sys.exit("mail-bridge: %s holds a password and others can read it: chmod 600 %s" % (CONF, CONF))
    except OSError:
        pass
    need("MAIL_USER", "the mailbox address"), need("MAIL_PASS", "its password")
    me = need("MAIL_ME", "your own address")
    if not re.fullmatch(r"[^\s\"\\<>]+@[^\s\"\\<>]+", me):
        sys.exit("mail-bridge: MAIL_ME is not a plain address: %s" % me)
    try:
        m = imap_open()
    except imaplib.IMAP4.abort as e:
        sys.exit("mail-bridge: the mail server hung up (%s)" % e)
    except imaplib.IMAP4.error as e:
        print("mail-bridge: the mail server refused the login (check MAIL_USER and MAIL_PASS): %s" % e, file=sys.stderr)
        sys.exit(2)
    except OSError as e:
        sys.exit("mail-bridge: cannot reach the mail server (%s)" % e)
    if argv:
        try:
            smtp_send(me, "iac mail bridge: check", "Both directions work. Reply to any mail from this address to reach the board.\n")
        except (smtplib.SMTPException, OSError) as e:
            sys.exit("mail-bridge: reading works, sending does not (%s)" % e)
        print("ok: logged in to read, and sent one mail to %s" % me)
        return
    room = need("IAC_ROOM", "the board directory")
    if not S.get("MAIL_MAX", "30").isdigit() or int(S.get("MAIL_MAX", 30)) < 1:
        sys.exit("mail-bridge: MAIL_MAX is not a positive number")
    if not os.path.exists(os.path.join(room, HUMAN + ".cur")):      # a new name: skip the board's history
        subprocess.run([IAC, "join", room, HUMAN], stdout=subprocess.DEVNULL)
    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    threading.Thread(target=egress, daemon=True).start()
    log("up: '%s' <-> %s; your mails -> '%s'" % (HUMAN, me, TARGET))
    refused, wait = set(), 5
    while True:
        try:
            if m is None:
                m = imap_open()
            while True:
                collect(m, refused)
                wait = 5
                idle(m, IDLE_S)
        except (imaplib.IMAP4.error, OSError) as e:
            log("mail connection lost (%s); again in %d s" % (e, wait))
            m = None
            time.sleep(wait)
            wait = min(wait * 2, 600)


if __name__ == "__main__":
    try:
        main()
    finally:
        if child and child.poll() is None:
            child.terminate()
