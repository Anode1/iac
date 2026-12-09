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
  3. examples/mail_bridge.py check       # logs in both ways, mails you one line
  4. examples/mail_bridge.py             # runs until stopped

Settings (environment, or that file; the environment wins):
  MAIL_USER     the mailbox the bridge logs in to, and the From of what it sends
  MAIL_PASS     its password
  MAIL_ME       your address: the ONLY sender obeyed and the only one written to
  MAIL_IMAP     default imaps://imap.gmail.com:993   (imap:// is unencrypted)
  MAIL_SMTP     default smtps://smtp.gmail.com:465   (smtp:// uses STARTTLS if offered)
  MAIL_AUTH     text the receiving server's Authentication-Results header must
                contain (default: dmarc=pass). A From line is trivial to forge;
                this is what tells your mail from a forgery. "none" turns the
                test off: do that only for a mailbox strangers cannot write to.
  IAC_ROOM      the board directory
  HUMAN         the name this bridge holds on the board (default: mail)
  TARGET        where your mails go (default: hub)
  MAIL_OFFLINE  optional command run when TARGET is not online, with your text in
                $MAIL_MSG; what it prints is mailed back to you, e.g.
                  MAIL_OFFLINE='claude -p "$MAIL_MSG" --allowedTools Read'
                Whoever passes the sender test can then run that agent: grant it
                only what you would let an email do.
  IAC           the iac binary (default: iac)

What becomes the board message: the text you wrote, without the quoted mail
under a reply. A new mail contributes its subject as the first line; a reply
("Re: ...") contributes the body only. A handled mail is marked read, and only
unread mail is looked at, so a restart posts nothing twice.

As the scheduler's mailer (results of tasks with --mail), no msmtp needed:
  TIME_MAILER=/path/to/mail_bridge.py     # called as: -s <subject> <address> < text
"""
import email
import email.policy
import email.utils
import html
import imaplib
import os
import re
import select
import signal
import smtplib
import subprocess
import sys
import threading
import time
from email.message import EmailMessage
from urllib.parse import urlsplit

KEYS = "MAIL_USER MAIL_PASS MAIL_ME MAIL_IMAP MAIL_SMTP MAIL_AUTH IAC_ROOM HUMAN TARGET MAIL_OFFLINE IAC".split()
CONF = os.environ.get("MAIL_CONF") or os.path.join(
    os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config"), "iac", "mail")
IDLE_S = 1200                               # servers drop an IDLE near 30 minutes: renew before that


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
AUTH = S.get("MAIL_AUTH", "dmarc=pass")


def need(key, what):
    if not S.get(key):
        sys.exit("mail-bridge: set %s (%s), in the environment or in %s" % (key, what, CONF))
    return S[key]


def log(text):
    print("[mail-bridge] " + text, file=sys.stderr, flush=True)


def smtp_send(to, subject, body):
    u = urlsplit(S.get("MAIL_SMTP", "smtps://smtp.gmail.com:465"))
    m = EmailMessage()
    m["From"], m["To"] = S["MAIL_USER"], to
    m["Subject"] = " ".join(subject.split())[:120] or "(no subject)"
    m["Date"] = email.utils.formatdate(localtime=True)
    m["Message-ID"] = email.utils.make_msgid()
    m["X-Iac-Bridge"] = HUMAN               # the bridge never obeys its own mail
    m.set_content(body)
    if u.scheme == "smtps":
        s = smtplib.SMTP_SSL(u.hostname, u.port or 465, timeout=60)
    else:
        s = smtplib.SMTP(u.hostname, u.port or 587, timeout=60)
        s.ehlo()
        if s.has_extn("starttls"):
            s.starttls()
            s.ehlo()
    with s:
        s.login(S["MAIL_USER"], S["MAIL_PASS"])
        s.send_message(m)


def mail_me(text, sender=""):
    """One board message -> one mail to MAIL_ME. Three tries, then it is reported lost."""
    first = text.strip().split("\n", 1)[0]
    subject = first if text.startswith("[") or not sender else "%s: %s" % (sender, first)
    for attempt in range(3):
        try:
            return smtp_send(S["MAIL_ME"], subject, text + "\n")
        except (smtplib.SMTPException, OSError) as e:
            log("could not send mail (%s)" % e)
            time.sleep(10 * attempt)
    log("gave up on a message for %s: %s" % (S["MAIL_ME"], first[:60]))


def imap_open():
    u = urlsplit(S.get("MAIL_IMAP", "imaps://imap.gmail.com:993"))
    if u.scheme == "imaps":
        m = imaplib.IMAP4_SSL(u.hostname, u.port or 993, timeout=60)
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
        line, buf = buf.split(b"\n", 1)
        line = line.strip()
        if line.startswith(tag):
            if not line.startswith(tag + b" OK"):
                raise m.error("the server refused IDLE: %s" % line.decode(errors="replace"))
            return
        if not done and line.endswith((b"EXISTS", b"RECENT")):
            m.send(b"DONE\r\n")
            done = True


def refusal(msg):
    """Why this mail is not obeyed, or '' when it is yours."""
    if email.utils.parseaddr(str(msg.get("From", "")))[1].lower() != S["MAIL_ME"].lower():
        return "the sender is not MAIL_ME"
    if msg.get("X-Iac-Bridge"):
        return "it is the bridge's own mail"
    if AUTH != "none":
        verdict = msg.get_all("Authentication-Results") or [""]   # the first is the receiving server's
        if AUTH not in str(verdict[0]):
            return "no '%s' from the receiving server: a forged sender, or set MAIL_AUTH" % AUTH
    return ""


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
        body = html.unescape(re.sub(r"<[^>]+>", "", re.sub(r"(?i)<br\s*/?>|</p>|</div>", "\n", body)))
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
        r = subprocess.run(["bash", "-c", S["MAIL_OFFLINE"]], env=dict(os.environ, MAIL_MSG=text, IAC_ROOM=S["IAC_ROOM"]),
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        out = r.stdout.strip() or "(no output)"
        mail_me(out if r.returncode == 0 else "FAILED: " + out)
    elif subprocess.run([IAC, "send", S["IAC_ROOM"], TARGET], input=text.encode(),
                        env=dict(os.environ, IAC_FROM=HUMAN)).returncode != 0:
        mail_me("could not post to the board")


def collect(m, refused):
    """Post every unread mail from MAIL_ME to the board, then mark it read."""
    data = m.uid("search", None, "UNSEEN", "FROM", '"%s"' % S["MAIL_ME"])[1]
    for uid in (data[0] or b"").split():
        if uid in refused:
            continue
        got = m.uid("fetch", uid, "(BODY.PEEK[])")[1]
        if not got or not isinstance(got[0], tuple):
            continue
        msg = email.message_from_bytes(got[0][1], policy=email.policy.default)
        why = refusal(msg)
        if why:                             # left unread in the mailbox, where you can see it
            refused.add(uid)
            log("ignored a mail from %s: %s" % (str(msg.get("From", "?")), why))
            continue
        text = message_of(msg)
        if text:
            deliver(text)
        m.uid("store", uid, "+FLAGS", "(\\Seen)")


child = None


def egress():
    """Board -> mail. Block on the board (a real wakeup) and mail each message for HUMAN."""
    global child
    while True:
        child = subprocess.Popen([IAC, "recv", S["IAC_ROOM"], HUMAN, "3600"],
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        out, err = child.communicate()
        if child.returncode == 0:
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
    need("IAC_ROOM", "the board directory")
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
