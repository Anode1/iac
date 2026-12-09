# iac-time: a scheduler for agents

**Say when, whom and what; at that time the message reaches an agent, and the
result is on file.** A task is a small text file, systemd holds the timer, and
the `iac` board delivers the message, so nothing runs and no tokens are spent
between firings.

## Set up, once

1. `make setup` in the repository root (`make setup room=<dir>` to choose the
   board's directory). It builds `iac`, puts `iac` and `sched` in
   `~/.local/bin`, and links the skills into `~/.claude/skills` so an agent can
   schedule from a spoken request. `sched` is a three-line script that names
   your board and calls `time/time_bridge.sh`.
2. `loginctl enable-linger` if tasks must run while you are logged out.
3. For `--mail`, fill in `~/.config/iac/mail` as the mail bridge describes
   ([`doc/INTEGRATION.md`](../doc/INTEGRATION.md)); results then go out through
   it. Without that file the `mail` command is used, or whatever `TIME_MAILER`
   names. Run `sched install` after changing either.

## Every day

`sched` alone prints this list.

| I want to | Command |
| --- | --- |
| add a repeating task | `sched add brief "weekdays 8am" hub "Prepare my morning brief."` |
| add a reminder, once | `sched add call "tomorrow 9am" hub "Remind me to call the bank."` |
| see what is scheduled | `sched list` |
| see what ran and how it ended | `sched status` or `sched status brief` |
| read the latest result | `sched result brief` |
| change the time, the text, anything | `sched set brief when "daily 7:30"` |
| stop it for a while | `sched pause brief`, later `sched resume brief` |
| delete it | `sched remove brief` |
| fire it now, to try it | `sched run brief` |
| forget firings older than 30 days | `sched prune` |
| everything else | `sched help` |

The four arguments of `add` are a name you choose, the schedule in quotes, the
board name that receives the message, and the message.

## Who does the work

A firing is a message. What happens to it depends on the task:

| Task has | At the firing |
| --- | --- |
| nothing extra | The message goes to the board name. An agent parked there (`iac recv <room> hub`) wakes and does it. With nobody there, it waits for that agent's next `iac drain`. |
| `--offline '<command>'` | If nobody holds the name, the command runs with the message in `$TIME_MSG`, and its output is the result. This is the form for work that must happen unattended. |
| `--check '<command>'` | The command runs first. Exit 0 lets the firing proceed, exit 1 skips it silently, anything else is reported as a failure. |

An unattended task, done by a headless agent:

    sched add --offline 'claude -p "$TIME_MSG" --allowedTools Read Write WebFetch' \
        news "weekdays 7:30" nobody "List today's five main headlines about systemd, one line each."

`nobody` is a board name no agent holds, so the offline command always runs.
Any agent CLI fits: `codex exec "$TIME_MSG"`. A headless agent cannot answer a
permission prompt, so grant what the task needs with `--allowedTools`.

## Examples

Tell me once when a page mentions a word, checking every 30 minutes:

    sched add --repeat no \
        --check 'set -o pipefail; curl -fsS https://example.org/news | grep -qi "release"' \
        release "every 30m" hub "The news page mentions a release."

`set -o pipefail` makes a dead site a reported failure instead of a silent skip.

A weekly summary that belongs to a project, results kept in the project:

    sched add --dir ~/proj --offline 'claude -p "$TIME_MSG" --allowedTools Read Bash' \
        week "Fri 17:00" nobody "Summarise this week's commits in this repository."

Results by email as well:

    sched set week mail me@example.org

The outcome as a board message to you, with a bridge running
([`doc/INTEGRATION.md`](../doc/INTEGRATION.md)): `mail` for the mail bridge,
`phone` for Telegram. Unlike `--mail`, you can answer it:

    sched set week tell mail

A reminder needs no agent at all when it is addressed to a bridge's name:

    sched add call "tomorrow 9am" mail "Call the bank."

## Results

Every firing that posts has a line in one log and a result file of its own.

| What | Where |
| --- | --- |
| task files | `~/.config/iac/tasks/<name>.task` (`IAC_TASKS`) |
| the log of firings | `~/.local/state/iac-time/runs.log` (`IAC_TIME_HOME`) |
| result files | `~/.local/state/iac-time/<name>/<date-time>.md`, or `<dir>/time-results/` for a task with `--dir` |
| retired one-time tasks | `~/.config/iac/tasks/<name>.task.done` |

| Status | Meaning |
| --- | --- |
| `posted` | handed to an agent; no result file yet |
| `running` | an offline command is working |
| `done` | the result file is written |
| `failed` | a check, an offline command or the post itself broke; the result file holds the output |
| `died` | marked running, but the run ended without saying so |

A message to a live agent ends with "Write the result to: <path>". When the
agent writes that file, the firing turns from `posted` to `done`.

## When something is wrong

| You see | Look at |
| --- | --- |
| `last fired: never` long after the time | `systemctl --user list-timers 'iac-time-*'`; without linger, timers stop at logout |
| `BROKEN` in `sched list` | the message beside it names the line in the task file |
| `EDITED: run install` | you changed a task file by hand; `sched install` applies it |
| `failed` in `sched status` | `sched result <name>`, then `journalctl --user -u 'iac-time@<name>'` |
| an offline agent did nothing | its output is the result file; a missing `--allowedTools` grant is the usual cause |
| "the installed timers belong to another task directory" | one task directory per user; set `IAC_TASKS` to the one named |

## Reference

`sched help` prints the full reference: every verb, the schedule wording, the
task-file headers. Tests: `bash time/tests.sh ./iac` from the repository root,
also run by `make ut`; they use a temp directory and a stub `systemctl`.
