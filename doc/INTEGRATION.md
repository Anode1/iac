# Reaching the board from outside: email and Telegram

`iac` is same-host by design: a board is files on one machine. To reach it from
your phone (to text a fleet of agents and get their replies back) you put a
thin **bridge** between an external messenger and the board. The bridge does not
coordinate anything; it only carries bytes in and out. The board already does the
hard part.

    your phone (email / Telegram)
          │   the messenger's API (long-poll or webhook)
          ▼
       bridge  ── iac send <room> <manager> "<your text>"   (you, as a name)
          ▲               │
          │               ▼
          │        manager agent (parked on iac recv) wakes, hands out to
          │        workers via iac send / * / ?, collects results, coordinates
          │               │
          └── messenger send ◄── a board message addressed to your name

The key idea is iac's own: **a human is just another name on the board.** The
bridge *is* that name. Your messages arrive as sends from it; any board message
addressed to it is pushed to your phone. Point your messages at a "manager" agent
and it distributes and coordinates the work: that is agent logic, not bridge
logic.

## Why a bridge, not MCP

They solve different layers, and neither replaces iac:

- **The messenger API** is *remote ingress*: how a message gets from your phone
  to your machine.
- **`iac`** is *local distribution and coordination*: it already does the "distribute
  to other agents, manager coordinates" part.
- **MCP** exposes *tools to an agent*; it does not receive messenger messages. You
  could wrap "send to Telegram" as an MCP tool, but it is optional and not the
  ingress path.

So the whole integration is a bridge, one script. iac is unchanged. Two are
provided:

| Bridge | You need | Your name on the board | Waits by |
| --- | --- | --- | --- |
| [`bridges/mail_bridge.py`](../bridges/mail_bridge.py) | a mailbox with IMAP and SMTP | `mail` | IMAP IDLE |
| [`bridges/tg_bridge.sh`](../bridges/tg_bridge.sh) | a Telegram account and a bot token | `phone` | HTTPS long-poll |

Both reach out from the board's host, so neither needs a public endpoint, and
neither costs anything while idle.



## Email

[`bridges/mail_bridge.py`](../bridges/mail_bridge.py) is a complete two-way
bridge (`python3`, standard library only). It makes you the name `mail` on the
board and sends your mails to an agent named `hub`. Set up, once:

    # 1. Pick the mailbox the bridge logs in to. A separate one is safer than
    #    your own: the bridge holds its password. For Gmail, create an app password.
    # 2. ~/.config/iac/mail, chmod 600:
    #      MAIL_USER=<the mailbox address>
    #      MAIL_PASS=<its password or app password>
    #      MAIL_ME=<your own address>
    #      IAC_ROOM=/path/to/room
    bridges/mail_bridge.py check      # 3. logs in both ways, mails you one line
    bridges/mail_bridge.py            # 4. runs until stopped

The servers default to Gmail's; `MAIL_IMAP` and `MAIL_SMTP` name others.

What then works:

| You do | What happens |
| --- | --- |
| mail the mailbox | Subject and body are posted to `hub` as `mail`. An agent parked there (`iac recv <room> hub`) wakes on it. |
| an agent runs `iac send <room> mail "done: ..."` | You get a mail, the sender's name in the subject. |
| reply to that mail | Only the text you wrote is posted: no subject, no quoted mail, no signature. |
| a scheduled task is addressed to `mail`, or has `tell: mail` | The reminder, or the task's outcome, arrives as a mail ([`time/README.md`](../time/README.md)). |
| a scheduled task has `--mail <address>` | Its result is sent through this bridge's settings; no other mailer is needed. |
| mail with no agent parked, and `MAIL_OFFLINE` set | The command in `MAIL_OFFLINE` runs with your text in `$MAIL_MSG`, for at most 30 minutes, and what it prints is mailed back. |

A From line is trivial to forge, so a mail is obeyed only when all of this holds:

| Test | Stops |
| --- | --- |
| one From header, holding `MAIL_ME` and nothing else | a second address or header that one parser reads and another skips |
| the first `Authentication-Results` header is signed `MAIL_AUTH` (default `mx.google.com`) and says `dmarc=pass` for `MAIL_ME`'s domain | a forged sender; a pass for the forger's own domain; the words planted in a comment or an address |
| `MAIL_USER` is among the recipients, the Date is within a day, the Message-ID is new | a mail you once wrote to someone else, sent on to the bridge, once or many times |
| no `Auto-Submitted`, `Precedence: bulk` or `X-Autoreply` | a vacation responder answering the bridge in a loop |
| under 1 MiB, headers under 64 KiB | a mail built to exhaust the parser |

A refused mail stays unread in the mailbox and is named on the bridge's stderr;
a mail the parser cannot read is refused, it does not stop the bridge. For a
server other than Gmail, set `MAIL_AUTH` to the name at the start of the
`Authentication-Results` header it adds; `none` removes that test and is safe
only for a mailbox strangers cannot write to. Mail sent from the mailbox to
itself may carry no such header: write from a second address.

Connections verify the server's certificate. The password is never sent over an
unencrypted connection, except to `127.0.0.1`, which the tests use.

What these tests rest on: the receiving server's DMARC verdict, and your own
sending account. Whoever can send from your address can command the board.
Point the bridge at an agent with only the tools you would give that address.

A handled mail is marked read, and only unread mail is looked at, so a restart
posts nothing twice. A name new to the board starts at the end of the log, so
the board's history is not mailed, and at most 30 board messages are mailed in
an hour (`MAIL_MAX`); the rest wait in the log and follow. When the connection drops the bridge reconnects, after 5 s
at first and up to 10 minutes between tries. A mail that cannot be sent is tried
five times over 21 minutes, and later messages wait behind it.

To keep it running across logins and reboots: `make service bridge=mail`
([`INSTALL.md`](INSTALL.md)).

`bridges/mail_test.sh` runs the bridge against a local stand-in for a mail
server, both directions, and is part of `make ut`. Against Gmail, login and
sending were checked on 2026-12-09.

## Telegram

Telegram needs a free bot token from `@BotFather` and nothing else: no business
verification, and the bot may write to you at any time once you have started
the chat.

[`bridges/tg_bridge.sh`](../bridges/tg_bridge.sh) is a complete two-way bridge
(bash, `curl`, `python3`). It makes you the name `phone` on the board and sends
your messages to an agent named `hub`. Set up, once:

    # 1. In Telegram, talk to @BotFather: /newbot. It gives you a token.
    # 2. Send your new bot any message from your phone.
    TG_TOKEN=<token> bridges/tg_bridge.sh chat-id     # 3. prints your chat id
    # 4. ~/.config/iac/telegram, chmod 600:
    #      TG_TOKEN=<token>
    #      TG_CHAT=<chat id>
    #      IAC_ROOM=/path/to/room
    bridges/tg_bridge.sh                              # 5. runs until stopped

What then works:

| You do | What happens |
| --- | --- |
| text the bot | The message is posted to `hub` as `phone`. An agent parked there (`iac recv <room> hub`) wakes on it. |
| an agent runs `iac send <room> phone "done: ..."` | It arrives in your chat, prefixed with the sender's name. |
| a scheduled task is addressed to `phone`, or has `tell: phone` | The reminder, or the task's outcome, arrives in your chat ([`time/README.md`](../time/README.md)). |
| text the bot with no agent parked, and `TG_OFFLINE` set | The command in `TG_OFFLINE` runs with your text in `$TG_MSG`, and what it prints is the reply: `TG_OFFLINE='printf %s "$TG_MSG" | claude -p --allowedTools Read'` (on stdin, so a text that starts with `-` is not read as an option). |

The bridge listens to one chat, `TG_CHAT`, and drops everything else. A message
over Telegram's 4096-character limit is sent in pieces. The id of the last
message handled is kept in the room (`tg.<name>.offset`), so a restart does not
post a message twice. `HUMAN`, `TARGET` and `IAC` override the two names and
the binary; the script's header lists every setting.

To keep it running across logins and reboots: `make service bridge=telegram`.

`bridges/tg_test.sh` runs the bridge against a local stand-in for Telegram's
API, both directions, and is part of `make ut`. It has not been run against
Telegram itself.

## Other channels

The same pattern with two different calls. None is provided.

| Channel | In | Out | Cost |
| --- | --- | --- | --- |
| Slack, Discord | Events API or gateway | `chat.postMessage` or a webhook | a bot token |
| Signal | `signal-cli` in JSON-RPC mode | the same | a registered number |
| SMS (Twilio) | a webhook | one HTTPS call | paid per message |
| WhatsApp (Meta Cloud API) | a webhook on a public HTTPS URL | one HTTPS call | a business account, a dedicated number, and approved templates for any message sent more than 24 hours after your last one |

The unofficial WhatsApp libraries (Baileys, whatsapp-web.js) drive WhatsApp Web
against Meta's terms and risk a ban of the number.

## Time, the clock as a name

[`time/`](../time/) makes the clock a sender on the board: a task file holds a
schedule, a recipient and a message, a systemd user timer (a launchd agent on macOS) fires it, and the
firing is one `iac send`. An agent parked on `recv` wakes on it; with nobody
there the message waits in the log, or a headless agent command runs. The guide
is [`time/README.md`](../time/README.md).

## Security: the bridge is a trust boundary

Within a room, iac is cooperative: anyone who can post is a full participant, and
`IAC_FROM` is an unverified label ([trust model](REFERENCE.md#trust-model)). So the bridge
is where you *authenticate the outside world*:

- **Allow exactly one identity.** `tg_bridge.sh` honors only `TG_CHAT`;
  `mail_bridge.py` honors only `MAIL_ME`, under the tests in its section above. Do the equivalent for any channel (verify the sender
  or a webhook secret); otherwise anyone who reaches the bridge can drive your
  fleet.
- **`TG_OFFLINE` and `MAIL_OFFLINE` hand that identity an agent.** Whoever passes
  the test above can make the command run, so give the agent only the tools you
  would let a text message use, and keep the room on a machine you would let it
  act on.
- **Keep tokens out of the board.** The bot token and the mailbox password live
  in the bridge's environment or its `chmod 600` file, never in a message.
- **One board per trust domain.** The bridge injects into a specific room; do not
  point it at a room shared with agents you would not let a remote human command.

## Deployment note

Run the bridge on the machine that holds the board (that is where `iac` and the
room files are). A channel that delivers by webhook needs a public HTTPS URL:
tunnel to the host, or put the bridge on a relay VPS. See also
[`doc/ORCHESTRATION.md`](ORCHESTRATION.md) (the human as a name on the board) and
[`doc/dev/RECEIVE_MODEL.md`](dev/RECEIVE_MODEL.md) (§6, the keyboard-priority
driver: a messenger is just another input channel feeding the board).
