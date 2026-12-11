# iac-time: a scheduler for agents

**Say when, whom and what; at that time the message reaches an agent, and the
result is on file.** A task is a small text file, systemd holds the timer (launchd on macOS), and
the `iac` board delivers the message, so nothing runs and no tokens are spent
between firings.

## Set up, once

`make setup` in the repository root builds `iac`, puts `iac` and `sched` in
`~/.local/bin`, and links the skills into `~/.claude/skills` so an agent can
schedule from a spoken request. `sched` is a three-line script that names your
board and calls `time/time_bridge.sh`.

Running while logged out, results by mail and a move to another machine are in
[`doc/INSTALL.md`](../doc/INSTALL.md).

## Every day

`sched` alone prints this list.

| I want to | Command |
| --- | --- |
| add a repeating task | `sched add brief "weekdays 8am" hub "Prepare my morning brief."` |
| add a reminder, once | `sched add call "tomorrow 9am" hub "Remind me to call the garage."` |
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

## Scenarios

Each has the sentence you can say to an agent that has the skill, and the
command it comes to. `mail` is the mail bridge's name on the board
([`doc/INTEGRATION.md`](../doc/INTEGRATION.md)); with the Telegram bridge it is
`phone`.

### Reminders: no agent runs, no tokens

"Remind me tomorrow at nine to call the garage."

    sched add call "tomorrow 9am" mail "Call the garage."

"Every weekday at half past five, remind me to log my hours."

    sched add hours "weekdays 17:30" mail "Log your hours."

### Watches: a shell check runs, and you hear only when it is true

"Tell me once if the root disk goes above 90%."

    sched add --repeat no \
        --check '[ "$(df --output=pcent / | tail -1 | tr -dc 0-9)" -gt 90 ]' \
        disk "every 15m" mail "The root disk is above 90%."

"Tell me once when the news page mentions a release."

    sched add --repeat no \
        --check 'set -o pipefail; curl -fsS https://example.org/news | grep -qi "release"' \
        release "every 30m" mail "The news page mentions a release."

`set -o pipefail` makes a dead site a reported failure instead of a silent skip.

"Each morning, tell me if the backup is older than two days."

    sched add --check '[ -z "$(find ~/backup/latest.tar -mtime -2 2>/dev/null)" ]' \
        backup "daily 08:00" mail "The backup is older than two days."

`--repeat no` reports a condition once and again only after it has been false;
without it a true check reports at every firing.

### Work: a headless agent runs at the time, tokens once per firing

"Every weekday at 7:30 mail me five headlines about systemd."

    sched add --mail me@example.org \
        --offline 'claude -p "$TIME_MSG" --allowedTools Read WebFetch' \
        news "weekdays 7:30" nobody "List today's five main headlines about systemd, one line each."

"Every Friday at five, summarise this week's commits in ~/proj; keep the results there and mail them."

    sched add --dir ~/proj --mail me@example.org \
        --offline 'claude -p "$TIME_MSG" --allowedTools Read Bash' \
        week "Fri 17:00" nobody "Summarise this week's commits in this repository."

"Each night at two, run the tests in ~/proj; if they fail, find out why and mail me."

    sched add --dir ~/proj --mail me@example.org \
        --check '! make -s ut >/dev/null 2>&1' \
        --offline 'claude -p "$TIME_MSG" --allowedTools Read Bash' \
        tests "daily 02:00" nobody "make ut fails in this repository. Find the failing test and say why."

The check costs nothing; the agent runs only on a night the tests fail.

### To a session that is already running

"Wake my session every weekday at eight to prepare the brief."

    sched add brief "weekdays 8am" hub "Prepare my morning brief."

The session parked on `hub` wakes holding its context. If it is not there, the
message waits in the log for its next `iac drain`.

### After adding

    sched run disk          # fire it once now, to see what it does
    sched status            # what ran and how it ended
    sched set week tell mail    # also send the outcome as a board message you can answer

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

## macOS

launchd agents hold the schedule, one per task in `~/Library/LaunchAgents`, and
the scheduler needs only what macOS ships. Three things differ from Linux:

| | Linux | macOS |
| --- | --- | --- |
| schedules | the wording above, or any systemd `OnCalendar` expression | the wording above, or day names with a time (`Mon..Fri 08:00`) |
| a firing missed while the machine was off | runs at the next start | lost; a one-time task runs at the next login |
| logged out | runs with `loginctl enable-linger` | does not run |

`launchctl list | grep iac-time` shows the loaded agents, and what a firing
wrote to stderr is in `~/.local/state/iac-time/launchd.log`.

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
