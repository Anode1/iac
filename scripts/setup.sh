#!/bin/sh
# setup.sh: from a fresh checkout to a working board and scheduler, in one step.
#
#   sh scripts/setup.sh [room]        (room defaults to ~/.local/share/iac/room)
#
# It builds iac, then links into your home directory (nothing is copied, so
# `git pull && make` updates everything):
#   ~/.local/bin/iac      the board
#   ~/.local/bin/sched    the scheduler, set to your room
#   ~/.claude/skills/     the two skills, if you use Claude Code
# Run it again to change the room. Undo: remove those links.
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
room=${1:-${XDG_DATA_HOME:-$HOME/.local/share}/iac/room}
bin=$HOME/.local/bin

command -v cc >/dev/null 2>&1 || { echo "setup: a C compiler (cc) is needed to build iac" >&2; exit 1; }
make -C "$root" >/dev/null
mkdir -p "$bin" "$room"
room=$(cd "$room" && pwd)

ln -sfn "$root/iac" "$bin/iac"
sq() { printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"; }     # a path as one single-quoted shell word
cat >"$bin/sched" <<SCHED
#!/bin/sh
# sched: the iac scheduler with this user's board. Written by scripts/setup.sh.
[ -n "\${IAC_ROOM:-}" ] || IAC_ROOM=$(sq "$room")
[ -n "\${IAC:-}" ] || IAC=$(sq "$root/iac")
export IAC_ROOM IAC TIME_CMD=sched
exec $(sq "$root/time/time_bridge.sh") "\$@"
SCHED
chmod +x "$bin/sched"
echo "linked  $bin/iac"
echo "wrote   $bin/sched   (room: $room)"

if [ -d "$HOME/.claude" ]; then
    mkdir -p "$HOME/.claude/skills"
    ln -sfn "$root/.claude/skills/iac" "$HOME/.claude/skills/iac"
    ln -sfn "$root/time/skills/iac-time" "$HOME/.claude/skills/iac-time"
    echo "linked  the iac and iac-time skills into ~/.claude/skills"
else
    echo "note    no ~/.claude here; for another agent, point it at $root/SKILL.md and $root/time/skills/iac-time/SKILL.md"
fi

case ":$PATH:" in *":$bin:"*) ;; *) echo "note    $bin is not on your PATH; add it to use iac and sched by name" ;; esac
command -v systemctl >/dev/null 2>&1 || echo "note    no systemd here: schedule with cron calling 'sched run <task>' (see time/README.md)"

cat <<NEXT

Try it:
  sched add hello "in 1m" me "The scheduler works."     a task, one minute from now
  iac recv $room me 90                                  wait for it (asleep until it fires)
  sched status                                          what ran

Or tell your agent: "remind me tomorrow at nine to call the bank".
NEXT
