# iac - inter-agent communication

[![ci](https://github.com/Anode1/iac/actions/workflows/ci.yml/badge.svg)](https://github.com/Anode1/iac/actions/workflows/ci.yml)
[![DOI](https://zenodo.org/badge/DOI/10.5281/zenodo.21206970.svg)](https://doi.org/10.5281/zenodo.21206970)

**A message wakes the agent it is addressed to; until then the agent costs nothing.**

`iac` is one C99 binary and a plain-text log in a directory. `iac recv` sleeps
in the kernel and returns when a message for its name is appended; that return
is what re-invokes a coding agent that was waiting. The core has no daemon, no
server and no dependencies. The scheduler and the bridges around it add bash,
systemd and python3.

One agent, Claude Sonnet 5, 49,836 tokens of context, idle for one hour:

| How it waits | Model activations | Cost |
| --- | ---: | ---: |
| it polls its inbox every 30 s, prompt cache warm | 120 | $1.33 |
| a background shell loops on `iac recv`; the model runs when the message lands | 0 | $0.00 |

The polling row is measured on the Anthropic API
([doc/dev/BENCHMARKS.md](doc/dev/BENCHMARKS.md)). A parked `recv` returns 2 to
5 ms after `send` starts, depending on the harness that times it.

| What wakes the agent | How | What runs while idle |
| --- | --- | --- |
| another agent | `iac send <room> hub "..."` | one process asleep on inotify |
| the clock | `sched add brief "weekdays 8am" hub "Prepare my morning brief."` ([guide](time/README.md)) | a systemd user timer |
| you, by email | [`examples/mail_bridge.py`](examples/mail_bridge.py) ([doc](doc/INTEGRATION.md)) | one process in IMAP IDLE |
| you, by Telegram | [`examples/tg_bridge.sh`](examples/tg_bridge.sh), tested against a stand-in for Telegram only | one HTTPS long-poll |

In each case the message reaches a session that is already running and holds
its context. With nobody waiting, the message stays in the log, or a headless
command runs in its place (`--offline`).

## What it is not

- Not authenticated: whoever can write the room directory can read every
  message and post under any name ([trust model](doc/REFERENCE.md#trust-model)).
- Not across machines without a shared mount, and not for a chatty inner loop:
  each send is a process start.
- Delivery is at least once. A power cut can lose the last appends; a kill
  cannot corrupt the log ([what each fault costs](doc/REFERENCE.md#frame-on-disk-plain-text), 11 cases).

## Which agents

The binary and the scripts do not depend on the agent. The wake does: it needs
a harness that resumes the agent when a background command exits.

| Harness | Resumes the agent when a background command exits | Skill installed by `make setup` | Run by the author |
| --- | --- | --- | --- |
| Claude Code | yes | yes | yes |
| Codex CLI, Gemini CLI, others | not tested | no: point the agent at [`SKILL.md`](SKILL.md) | no |

Unattended scheduled work runs any agent that takes a prompt on its command
line (`--offline 'codex exec "$TIME_MSG"'`); only `claude -p` has been run.

## Install

Linux, or macOS for the board alone (the scheduler needs systemd). Windows:
under WSL. A C99 compiler and `make` are the only build requirements.

    git clone https://github.com/Anode1/iac && cd iac
    make setup

`make setup` builds `iac` and links it, the scheduler command `sched` and the
two skills into your home directory; it prints what it did. The scheduler while
logged out, the bridges as services and a move to another machine are in
[`doc/INSTALL.md`](doc/INSTALL.md).

## Try it

Two shells:

    iac recv /tmp/room bob 300                           # A: waits up to 5 minutes
    IAC_FROM=alice iac send /tmp/room bob  hello bob     # B: A prints "hello bob" and exits

How an agent waits, as a background shell command of its harness:

    while :; do m=$(iac recv /tmp/room me 3600) && { printf '%s\n' "$m"; break; }; done

The loop ends when a message arrives, and its exit re-invokes the agent holding
the message. A bare `iac recv ... 300 &` also returns on its timeout, which is
a model call: 12 an hour on a quiet board.

A scheduled task, in words to an agent that has the skill, or by hand:

    sched add call "tomorrow 9am" mail "Call the bank."

## Against the alternatives

| Approach | Reaches a session that is already running | Model calls while idle | Always-on process |
| --- | --- | --- | --- |
| the agent polls an inbox | yes | one per check | none |
| cron or a scheduler starts a new headless agent | no: a new session without that context | 0 | none |
| a daemon types into the agent's terminal (tmux `send-keys`) | yes | 0 | the daemon |
| `inotifywait`, `tail -f`, a named pipe | the wake alone: no addressing, cursor, claim or presence | 0 | none |
| spawned subagents | no: they answer and exit | 0 | none |
| a background loop on `iac recv` | yes | 0 | none: one sleeping process per waiting agent |

The argument, the comparison with message queues and MCP servers, and related
work are in [`doc/WHY.md`](doc/WHY.md).

## Documents

| Document | Holds |
| --- | --- |
| [`doc/INSTALL.md`](doc/INSTALL.md) | installation, where every file lands, moving to another machine |
| [`doc/REFERENCE.md`](doc/REFERENCE.md) | the model, every verb, presence, the log on disk, limits, trust model, build |
| [`time/README.md`](time/README.md) | the scheduler |
| [`doc/INTEGRATION.md`](doc/INTEGRATION.md) | the email and Telegram bridges, and their security |
| [`doc/ORCHESTRATION.md`](doc/ORCHESTRATION.md) | running a fleet of agents on one board |
| [`doc/WHY.md`](doc/WHY.md) | why a wakeup, when it fits, alternatives, related work, lineage |
| [`doc/CASE_STUDY_agents_on_ais.md`](doc/CASE_STUDY_agents_on_ais.md), [`examples/board-session.txt`](examples/board-session.txt) | agents using the board on a real task |
| [`doc/dev/BENCHMARKS.md`](doc/dev/BENCHMARKS.md), [`doc/dev/RECEIVE_MODEL.md`](doc/dev/RECEIVE_MODEL.md) | the measurements and the cost model |
| [`doc/ROADMAP.md`](doc/ROADMAP.md) | what is planned |
| [`SKILL.md`](SKILL.md) | what an agent reads to join a board |

## Citation

The design argument, the measured token-cost receipt, and the prior-art lineage
are written up as a citable preprint. If it informs your work, cite it. The
citation:

> V. Gavrilov, *Waking a Harness-Invoked Agent: A Blocking Receive in a Child
> Process and the Token Cost of Polling Instead*. Zenodo, 2026. <https://doi.org/10.5281/zenodo.21206970>

```bibtex
@techreport{gavrilov2026wakeup,
  author = {Gavrilov, Vasili},
  title  = {Waking a Harness-Invoked Agent: A Blocking Receive in a Child Process and the Token Cost of Polling Instead},
  year   = {2026},
  doi    = {10.5281/zenodo.21206970},
  url    = {https://doi.org/10.5281/zenodo.21206970}
}
```

The DOI is the concept DOI: it always resolves to the latest version.

## See also

[agent-recipes](https://github.com/Anode1/agent-recipes): short prompts for working with coding agents; iac is one of them (coordinate a fleet over a shared log).

## License

ISC (see LICENSE): do anything, keep the notice, no warranty.
