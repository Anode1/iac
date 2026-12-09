---
name: iac-time
description: Schedule something for later or on a repeating schedule, and report on scheduled tasks. Use when the user says "every morning", "each Friday", "remind me", "check X every N minutes", "tell me if/when", asks what is scheduled, asks what a scheduled task produced, or wants a scheduled task cancelled. Also use when a board message starting "[time:" arrives.
---

# iac-time: schedule tasks in plain words

The user never needs to see cron or systemd. The command is `sched` when it is
on the PATH (it knows the board). Otherwise it is `time_bridge.sh` in the plugin
root, two directories above the real location of this file, with `IAC_ROOM` set
to the board directory. The examples below write `time_bridge.sh`; `sched`
takes the same arguments. `time/README.md` beside the script is the user guide.

## Schedule

    time_bridge.sh add [options] <task-name> "<when>" <to> "<message>"

- `<when>`, repeating: `every 15m`, `every 2 hours`, `hourly`, `daily 08:00`,
  `weekdays 8am`, `weekends 10:00`, `every Friday 17:00`.
- `<when>`, once: `in 20m`, `today 17:00`, `tomorrow 9am`, `at 2026-12-24 18:00`.
  Use these for "remind me". The task retires itself after it fires.
- `<to>`: the board name that does the work when the time comes. Use your own
  name if you stay parked on `iac recv`.
- `<message>`: the instruction as the receiving agent will read it, with no
  memory of this conversation. Write it complete: what to do, with which files
  or addresses, and who gets the answer.

Options go before the task name:

| Option | Use it when |
| --- | --- |
| `--check '<command>'` | The task watches a condition. Exit 0 posts the message with the command's output; exit 1 stays silent and costs no tokens. |
| `--repeat no` | With a check: tell the user once when the condition appears, and again only after it has cleared. Use it for "tell me when". |
| `--offline '<command>'` | The work must happen with no agent on the board. The command gets the message in `$TIME_MSG` and the result path in `$TIME_RESULT`, e.g. `claude -p "$TIME_MSG" --allowedTools Read Write`. |
| `--dir <project dir>` | The task belongs to a project. Commands run there and results go to `<dir>/time-results/`. |
| `--mail <address>` | The user wants offline results and failures by email. |
| `--tell <name>` | Someone besides the worker should learn the outcome, e.g. `--tell mail` or `--tell phone` when the mail or Telegram bridge is on the board. |

Ask the user before adding `--offline` or `--check`: they run commands unattended.
Then tell the user the task name and the schedule in their own words.

## Change, pause, cancel

    time_bridge.sh set <task-name> <field> <value>   # when, to, message, check, offline, dir, mail, repeat
    time_bridge.sh pause <task-name>                 # keep the task, stop its schedule
    time_bridge.sh resume <task-name>
    time_bridge.sh remove <task-name>

`add` refuses a name that exists. Change a task with `set`, which keeps its other
fields.

## When a firing reaches you

A message `[time:<task-name>] ...` is a scheduled task firing. Do what it says,
and write the result to the path on its last line ("Write the result to: ..."):
that file is how the task shows as done. `[time:<task-name>] FAILED: ...` means
the task itself broke; tell the user and name the result file.

## Report

    time_bridge.sh list                  # tasks, schedules, last firing; PAUSED and BROKEN are marked
    time_bridge.sh show <task-name>      # the task and its last firings
    time_bridge.sh status [task-name] [N]  # last N firings: status and result file
    time_bridge.sh result <task-name>    # print the latest result

Statuses: `posted` (handed to an agent, no result yet), `running`, `done`,
`failed`, `died`. When the user asks what a task produced, read the result file
that `status` names.
