#!/usr/bin/env bash
# tg_bridge.sh: relay one Telegram chat <-> one iac name (a reference bridge).
#
# It makes YOU a name on the board, reachable from your phone: your Telegram
# messages are posted to the board as that name, and any board message addressed
# to that name is delivered to your phone. The board (iac) does the fan-out and
# coordination; this bridge only carries bytes in and out, one chat, two ways.
#
#   your phone (Telegram)  <->  tg_bridge.sh  <->  iac board  <->  agents
#
# Deps: bash, curl, python3, base64. Needs no public endpoint: Telegram
# long-polling reaches out, so it runs on the board's own host behind NAT.
#
# Set up, once:
#   1. In Telegram, talk to @BotFather: /newbot. It gives you a token.
#   2. Send your new bot any message from your phone.
#   3. TG_TOKEN=<token> examples/tg_bridge.sh chat-id      # prints your chat id
#   4. Put both in ~/.config/iac/telegram (chmod 600), one per line:
#        TG_TOKEN=<token>
#        TG_CHAT=<chat id>
#        IAC_ROOM=/path/to/room
#   5. examples/tg_bridge.sh                                # runs until stopped
#
# Settings (environment, or that file; the environment wins):
#   TG_TOKEN    the bot token
#   TG_CHAT     your chat id: the ONLY chat this bridge listens to or writes to
#   IAC_ROOM    the board directory
#   HUMAN       the name this bridge holds on the board (default: phone)
#   TARGET      where your messages go (default: hub)
#   TG_OFFLINE  optional command run when TARGET is not online, with your message
#               in $TG_MSG; what it prints is sent back to you. With it the phone
#               works with no agent parked on the board, e.g.
#                 TG_OFFLINE='printf %s "$TG_MSG" | claude -p --allowedTools Read'
#               (on stdin, so a text that starts with "-" is not read as an option)
#               Whoever can write to your chat can then run that agent: grant it
#               only what you would let a text message do.
#   IAC         the iac binary (default: iac)
#   TG_API      the API host (default: https://api.telegram.org); tests point it
#               at a local stand-in
set -euo pipefail

CONF=${TG_CONF:-${XDG_CONFIG_HOME:-$HOME/.config}/iac/telegram}
if [ -r "$CONF" ]; then                     # KEY=value lines; a value already in the environment wins
    while IFS='=' read -r k v; do
        case $k in TG_TOKEN|TG_CHAT|IAC_ROOM|HUMAN|TARGET|TG_OFFLINE|IAC|TG_API) [ -n "${!k:-}" ] || printf -v "$k" %s "$v" ;; esac
    done <"$CONF"
fi

IAC=${IAC:-iac}
HUMAN=${HUMAN:-phone}
TARGET=${TARGET:-hub}
: "${TG_TOKEN:?set TG_TOKEN (from @BotFather), in the environment or in $CONF}"
API="${TG_API:-https://api.telegram.org}/bot$TG_TOKEN"
# The token is part of the URL, so the URL reaches curl through a file descriptor
# and never appears in the process list.
api() { local method=$1; shift; curl -sS -K <(printf 'url = "%s"\n' "$API/$method") "$@"; }
MAXLEN=4000                                 # Telegram refuses a message over 4096 characters

# stdin: a getUpdates reply. stdout: one line per text message, "update_id<TAB>chat_id<TAB>base64(text)".
updates() {
    python3 -c '
import sys, json, base64
try: d = json.load(sys.stdin)
except Exception: sys.exit(0)
for u in d.get("result", []):
    m = u.get("message") or {}
    i, c, t = u.get("update_id"), (m.get("chat") or {}).get("id"), m.get("text") or ""
    if type(i) is int and i >= 0 and type(c) is int and isinstance(t, str):   # numbers only: bash does arithmetic on the id
        print("%d\t%d\t%s" % (i, c, base64.b64encode(t.encode()).decode()))'
}

tg_ok() { python3 -c 'import sys, json; sys.exit(0 if json.load(sys.stdin).get("ok") else 1)' 2>/dev/null; }

if [ "${1:-}" = chat-id ]; then             # who has written to the bot: pick your own line
    api getUpdates | python3 -c '
import sys, json
seen = {}
for u in json.load(sys.stdin).get("result", []):
    c = (u.get("message") or {}).get("chat") or {}
    if "id" in c: seen[c["id"]] = " ".join(str(c.get(k, "")) for k in ("first_name", "last_name", "username")).strip()
for i, n in seen.items(): print("%s\t%s" % (i, n))
if not seen: sys.exit("no messages yet: send your bot a message from your phone, then run this again")'
    exit
fi

: "${TG_CHAT:?set TG_CHAT (your chat id: run this script with the argument chat-id)}"
: "${IAC_ROOM:?set IAC_ROOM (the board directory)}"
api getMe | tg_ok || { echo "tg-bridge: Telegram refused the token (check TG_TOKEN)" >&2; exit 2; }

tg_send() {                                 # $1 = text -> your chat, in pieces Telegram accepts
    local text=$1
    while [ -n "$text" ]; do
        printf '%s' "${text:0:MAXLEN}" | api sendMessage --data-urlencode "chat_id=$TG_CHAT" \
            --data-urlencode text@- >/dev/null || true
        text=${text:MAXLEN}
    done
}

online() { [ "$("$IAC" who "$IAC_ROOM" 2>/dev/null | awk -v n="$1" '$1==n{print $2}')" = online ]; }

# A name new to the board starts at the end of the log: what was posted before
# the bridge first ran is not sent to the phone.
[ -e "$IAC_ROOM/$HUMAN.cur" ] || "$IAC" join "$IAC_ROOM" "$HUMAN" >/dev/null
ERR=$(mktemp)
trap 'rm -f "$ERR"; kill 0' EXIT INT TERM   # take the egress child down with us

# EGRESS: board -> Telegram. Block on the board (a real wakeup) and forward each
# message for HUMAN, with its sender unless the message names one itself.
( while :; do
      if msg=$("$IAC" recv "$IAC_ROOM" "$HUMAN" 3600 2>"$ERR"); then
          from=$(sed -n 's/^iac: from \([^ ]*\) .*/\1/p' "$ERR" | head -1)
          case $msg in "["*) tg_send "$msg" ;; *) tg_send "${from:+$from: }$msg" ;; esac
      else
          [ $? -eq 1 ] || sleep 5           # an error, not a timeout: do not spin on it
      fi
  done ) &

# INGRESS: Telegram -> board. Long-poll for messages; post each one from the
# trusted chat to TARGET, as HUMAN. base64 keeps multi-line and odd text intact.
echo "[tg-bridge] up: '$HUMAN' <-> Telegram chat $TG_CHAT; your messages -> '$TARGET'" >&2
# The next update id is kept in the room, so a restart does not post again what
# the last run already posted (Telegram re-sends whatever was not acknowledged).
OFF=$IAC_ROOM/tg.$HUMAN.offset
mkdir -p "$IAC_ROOM"
offset=$(cat "$OFF" 2>/dev/null || echo 0)
case $offset in ''|*[!0-9]*) offset=0 ;; esac
wait=5                                      # seconds before the next try after a refusal; doubles up to 300
while :; do
    resp=$(api "getUpdates?offset=$offset&timeout=25&allowed_updates=%5B%22message%22%5D") \
        && printf '%s' "$resp" | tg_ok || { sleep "$wait"; wait=$((wait < 300 ? wait * 2 : 300)); continue; }
    wait=5
    while IFS=$'\t' read -r id chat text64; do
        case $id in ''|*[!0-9]*) continue ;; esac
        offset=$((id + 1))
        [ "$chat" = "$TG_CHAT" ] || { echo "$offset" >"$OFF"; continue; }   # ignore anyone but you
        text=$(printf '%s' "$text64" | base64 -d 2>/dev/null) || continue
        [ -n "$text" ] || continue
        if [ -n "${TG_OFFLINE:-}" ] && ! online "$TARGET"; then
            out=$(TG_MSG=$text IAC_ROOM=$IAC_ROOM bash -c "$TG_OFFLINE" 2>&1) || out="FAILED: $out"
            tg_send "${out:-(no output)}"
        else
            printf '%s' "$text" | IAC_FROM="$HUMAN" "$IAC" send "$IAC_ROOM" "$TARGET" \
                || tg_send "could not post to the board"
        fi
        echo "$offset" >"$OFF"
    done < <(printf '%s' "$resp" | updates)
done
