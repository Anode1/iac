# iac and loop engineering

"Loop engineering" is the practice of running a coding agent repeatedly until a
check passes or a job appears. This page says which loops `iac` replaces, which
it does not, and what the difference costs.

The same argument as an essay, with the history of the mechanism:
[Why does an idle agent cost $1.33 an hour?](https://gavr144.substack.com/p/why-does-an-idle-agent-cost-133-an)

## Three things called a loop

| Loop | What it does | What `iac` changes |
| --- | --- | --- |
| a work loop (the "Ralph loop") | runs the agent on one prompt, pass after pass, until tests or a linter pass | nothing: the agent is working, and the tokens buy work |
| a polling loop (`/loop 5m`, cron with a headless agent, an agent polling an inbox) | runs the agent every N minutes to see whether there is anything to do | the look is a shell check or a kernel wait; the model runs only when there is something |
| loops that hand work to each other (planner, worker, reviewer) | each agent finishes and must rouse the next | a message on the board wakes the next agent; a `?` message goes to whichever worker is free |

## What polling costs

Every poll is a model call over the whole context, whether or not anything
changed. Measured on the Anthropic API ([dev/BENCHMARKS.md](dev/BENCHMARKS.md)):

| One agent polling for an hour | Model calls | Cost |
| --- | ---: | ---: |
| Sonnet 5, 50k tokens of context, a poll every 30 s, prompt cache warm | 120 | $1.33 |
| Fable 5.1, 61k tokens of context, a poll every 30 s | 120 | $1.96 |
| Fable 5.1, 61k tokens of context, a poll every 10 minutes | 6 | $4.6 |
| the same agent behind `iac recv`, or a `sched` task with `--check` | 0 until there is something | $0.00 |

Polling less often costs more in the third row: after ten minutes the prompt
cache has expired and each poll rewrites it.

## The same loop, with the wait outside the model

A loop has three parts: what starts a pass, the agent that works, and the check
that stops it. A polling loop puts all three inside a model call. `iac` moves the
first and the third out:

| Part | In a polling loop | With `iac` |
| --- | --- | --- |
| what starts a pass | a timer firing the agent | a message arriving (`iac recv`), or the clock (`sched`) |
| the check | the agent reads the state and decides | `--check '<shell command>'`, run before any agent |
| the agent | runs at every pass | runs when the check is true or a message is addressed to it |

Nightly tests as a loop of this kind: the check runs every night at no token
cost, and the agent runs only on a night the tests fail.

    sched add --dir ~/proj --mail me@example.org \
        --check '! make -s ut >/dev/null 2>&1' \
        --offline 'claude -p "$TIME_MSG" --allowedTools Read Bash' \
        tests "daily 02:00" nobody "make ut fails in this repository. Find the failing test and say why."

## Limits

`iac` does not run a work loop for you and has no notion of "until done"; use a
Ralph loop or your harness for that, and let `iac` start it. The wake has been
run with Claude Code only ([which agents](../README.md#which-agents)). The
scheduler needs Linux with systemd, or macOS.
