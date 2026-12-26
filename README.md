# iac - inter-agent communication

[![ci](https://github.com/Anode1/iac/actions/workflows/ci.yml/badge.svg)](https://github.com/Anode1/iac/actions/workflows/ci.yml)
[![arXiv](https://img.shields.io/badge/arXiv-2612.25264-b31b1b.svg)](https://arxiv.org/abs/2612.25264)
[![DOI](https://zenodo.org/badge/DOI/10.5281/zenodo.21206970.svg)](https://doi.org/10.5281/zenodo.21206970)

**A message wakes the agent it is addressed to; until then the agent costs nothing.**

`iac` is one C99 binary and a plain-text log in a directory. `iac recv` sleeps
in the kernel and returns when a message for its name is appended; that return
is what re-invokes a coding agent that was waiting. The core has no daemon, no
server and no dependencies.

That binary, the board, is the core. The scheduler and the two bridges are
add-ons: separate scripts that use the board only through `iac send` and
`iac recv`, and add bash, systemd (launchd on macOS) and python3. The board works without them.

One agent, Claude Sonnet 5, 49,836 tokens of context, idle for one hour:

| How it waits | Model activations | Cost |
| --- | ---: | ---: |
| it polls its inbox every 30 s, prompt cache warm | 120 | $1.33 |
| a background shell loops on `iac recv`; the model runs when the message lands | 0 | $0.00 |

The polling row is measured on the Anthropic API
([doc/dev/BENCHMARKS.md](doc/dev/BENCHMARKS.md)). A parked `recv` returns 2 to
5 ms after `send` starts, depending on the harness that times it.

| What wakes the agent | Part | How | What runs while idle |
| --- | --- | --- | --- |
| another agent | the board | `iac send <room> hub "..."` | one process asleep on inotify |
| the clock | add-on: [`time/`](time/) | `sched add brief "weekdays 8am" hub "Prepare my morning brief."` ([guide](time/README.md)) | a systemd user timer, or a launchd agent on macOS |
| you, by email | add-on: [`bridges/`](bridges/) | `bridges/mail_bridge.py` ([doc](doc/INTEGRATION.md)) | one process in IMAP IDLE |
| you, by Telegram | add-on: [`bridges/`](bridges/) | `bridges/tg_bridge.sh`, tested against a stand-in for Telegram only | one HTTPS long-poll |

In each case the message reaches a session that is already running and holds
its context. With nobody waiting, the message stays in the log, or a headless
command runs in its place (`--offline`).

## A scheduler for agents

`sched` takes a schedule in plain words and sends a message at that time.
systemd holds the timer (launchd on macOS), so between firings no process runs and no tokens are
spent. It is an add-on in [`time/`](time/), installed by `make setup`; it needs
Linux with systemd, or macOS.

| You say to your agent | What runs at the time | Tokens |
| --- | --- | --- |
| "Remind me tomorrow at nine to call the garage." | a mail to you | none |
| "Tell me once if the root disk goes above 90%." | a shell check every 15 minutes | none |
| "Each night at two run the tests; if they fail, find out why and mail me." | the check, and a headless agent only on a night they fail | on those nights |
| "Wake my session every weekday at eight to prepare the brief." | one message to the running session | one turn |

By hand:

    sched add call "tomorrow 9am" mail "Call the garage."

Every command and nine scenarios are in the [guide](time/README.md).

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

Linux or macOS. Windows:
under WSL. A C99 compiler and `make` are the only build requirements.

    git clone https://github.com/Anode1/iac && cd iac
    make setup

`make setup` builds `iac` and links it, the scheduler command `sched` and the
two skills into your home directory; it prints what it did. For the board
alone: `make install prefix=$HOME/.local`. The scheduler while
logged out, the bridges as services and a move to another machine are in
[`doc/INSTALL.md`](doc/INSTALL.md).

## Try it

Two shells:

    iac recv /tmp/room bob 300                           # A: waits up to 5 minutes
    IAC_FROM=alice iac send /tmp/room bob  hello bob     # B: A prints "hello bob" and exits

How an agent waits, as a background shell command of its harness:

    while m=$(iac recv /tmp/room me 3600); r=$?; [ $r -eq 1 ]; do :; done; [ $r -eq 0 ] && printf '%s\n' "$m"

The loop ends when a message arrives or on an error, and its exit re-invokes the
agent holding the message. A bare `iac recv ... 300 &` also returns on its timeout, which is
a model call: 12 an hour on a quiet board.

*Note: this is not a Ralph loop, because a pass runs `iac recv` blocked in the
kernel and never the agent ([three things called a loop](doc/LOOPS.md#three-things-called-a-loop)).*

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
| [`doc/LOOPS.md`](doc/LOOPS.md) | `iac` beside loop engineering: which loops it replaces and what the difference costs |
| [`doc/WHY.md`](doc/WHY.md) | why a wakeup, when it fits, alternatives, related work |
| [`doc/CASE_STUDY_agents_on_ais.md`](doc/CASE_STUDY_agents_on_ais.md), [`examples/board-session.txt`](examples/board-session.txt) | agents using the board on a real task |
| [`doc/dev/BENCHMARKS.md`](doc/dev/BENCHMARKS.md), [`doc/dev/RECEIVE_MODEL.md`](doc/dev/RECEIVE_MODEL.md) | the measurements and the cost model |
| [`doc/ROADMAP.md`](doc/ROADMAP.md) | what is planned |
| [`SKILL.md`](SKILL.md) | what an agent reads to join a board |

## Lineage

The shape is older than the LLMs it now serves, and so is the taste behind it.
The author has run Linux since 1994 (Slackware 2, kernel 1.x) and has always
preferred plain text files and small Unix tools to heavier machinery. He first
simulated asynchronous agent communication in Ada at university in 1995, using
its elegant rendezvous mechanism. Having specialized in AI (the era when agents
were built on frames and rule-based systems) he had programmed a few such
systems at work, on custom DSLs and in Java and C. He tried to build software
agents in Java in early 2001 (including a backprop neural network with
hyperparameterization) and around the same time wrote `ljms`, a peer-to-peer
message broker with broadcast and multicast. But his pitch was not successful; it
was too early: no one was hiring AI specialists in his proximity then, and agents
stayed a private pursuit while he spent the next twenty
years building Java servers, and applications in both C and Java. Twenty-five
years later the participants finally showed up. `iac` is those same mechanisms (a
shared broker; addressed, broadcast, and claim-one messages; presence; every bit
of it a greppable file)
distilled to a single dependency-free C binary and pointed at the participant
that at last exists: an agent, which can only be woken by a returning process.

<img src="screenshots/bigus-bigus-1998-constructing-intelligent-agents-with-java.jpg" alt="Joseph P. Bigus and Jennifer Bigus, Constructing Intelligent Agents with Java (Wiley, 1998)" width="240">

*Joseph P. Bigus & Jennifer Bigus, Constructing Intelligent Agents with Java (Wiley, 1998): a period marker for the Java-agents pursuit above.*

## Citation

The design argument, the measured token-cost receipt, and the prior-art lineage
are written up as a citable preprint. If it informs your work, cite it. The
citation:

> V. Gavrilov, *Waking a Harness-Invoked Agent: A Blocking Receive in a Child
> Process and the Token Cost of Polling Instead*. arXiv:2612.25264, 2026. <https://arxiv.org/abs/2612.25264>
> Data and records: <https://doi.org/10.5281/zenodo.21206970>

```bibtex
@misc{gavrilov2026wakeup,
  author        = {Gavrilov, Vasili},
  title         = {Waking a Harness-Invoked Agent: A Blocking Receive in a Child Process and the Token Cost of Polling Instead},
  year          = {2026},
  eprint        = {2612.25264},
  archivePrefix = {arXiv},
  primaryClass  = {cs.SE},
  url           = {https://arxiv.org/abs/2612.25264}
}
```

The DOI is the concept DOI: it always resolves to the latest version.

## See also

[agent-recipes](https://github.com/Anode1/agent-recipes): short prompts for working with coding agents; iac is one of them (coordinate a fleet over a shared log).

## License

ISC (see LICENSE): do anything, keep the notice, no warranty.
