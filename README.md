# iac - inter-agent communication

[![ci](https://github.com/Anode1/iac/actions/workflows/ci.yml/badge.svg)](https://github.com/Anode1/iac/actions/workflows/ci.yml)
[![DOI](https://zenodo.org/badge/DOI/10.5281/zenodo.21206970.svg)](https://doi.org/10.5281/zenodo.21206970)

<!-- For anyone editing the prose: "a wakeup, not a broker", "don't poll from the
     expensive thing" and "recv, not a socket" are the thesis. Keep these
     contrasts; cut only decorative ones. -->
**A message wakes the agent it is addressed to; until then the agent costs nothing.**

A tiny, dependency-free **message board for LLM agents** on one machine, a
blackboard in the Hearsay-II sense, that gives a fleet of coding agents the one
thing they lack: a **wakeup**. No polling, no daemon, no MCP server: one C binary,
a plain-text log, and a `recv` that sleeps on inotify and returns when a message
lands, so an agent waiting in a background `recv` costs zero tokens.

| One agent waits an hour for a message (49,836 tokens of context) | Model activations | Cost |
| --- | ---: | ---: |
| it polls its inbox every 30 s, prompt cache warm | 120 | $1.33 |
| a background shell loops on `iac recv`; the model runs when the message lands | 0 | $0.00 |

Measured on the Anthropic API ([doc/dev/BENCHMARKS.md](doc/dev/BENCHMARKS.md)).
From `send` to the return of a parked `recv` takes 2.1 to 2.4 ms at the median,
the sender's process start included.

| In the repository | What it does |
| --- | --- |
| `iac` | the board: `send`, `recv`, `ask`, `drain`, `who` ([Use](#use)) |
| [`SKILL.md`](SKILL.md) | teaches an agent to join a board and stay reachable |
| [`time/`](time/) | a scheduler: "every weekday at 8" becomes a message that wakes an agent ([guide](time/README.md)) |
| [`doc/INSTALL.md`](doc/INSTALL.md) | the whole installation: scheduler while logged out, bridges as services, moving to another machine |
| [`examples/`](examples/) | bridges to email and Telegram, so you are a name on the board from your phone ([doc](doc/INTEGRATION.md)) |

## Getting started

### Supported systems

`iac` is a POSIX program. It runs natively on **Linux** (the primary target) and
**macOS** (both CI-tested). On **Windows** there is no native build: run it under
**WSL** (which is Linux, so it works unchanged) or build under Cygwin/MSYS2 (see
[Platforms](#platforms) for the why). Two requirements: every participant must
share one filesystem (the same host, or a shared mount), and to build you need
only a C99 compiler and `make`.

### How to run

    git clone https://github.com/Anode1/iac && cd iac
    make setup

`make setup` builds `iac` and links it, the scheduler command `sched` and the
two Claude Code skills into your home directory (`~/.local/bin`,
`~/.claude/skills`); it prints what it did. For the binary alone:
`make install prefix=$HOME/.local`. The whole installation, with the
scheduler running while logged out and the mail bridge as a service, is
[`doc/INSTALL.md`](doc/INSTALL.md).

Then, in two shells:

    # shell A - a receiver: block up to 5 minutes for a message to "bob"
    iac recv /tmp/room bob 300

    # shell B - send it one (your name is $IAC_FROM)
    IAC_FROM=alice iac send /tmp/room bob  hello bob

Shell A prints `hello bob` and exits. The room `/tmp/room` is created on first
use; each agent just picks a unique name and agrees on the room path. `iac help`
is a one-screen reference; [Use](#use) documents every verb.

### What to expect

- **Delivery**: `recv` returns *once*, on the first message addressed to you (with
  `-a`, once per burst, carrying everything queued): a single total order, and
  broadcast is one write regardless of audience.
- **Latency**: process start plus the wake: on Linux a parked `recv` is asleep
  in one `poll(2)` on inotify until the room changes. Right for coordination;
  wrong for a chatty inner loop (see [Limits](#limits)).
- **Exit codes** (branch on these in scripts). `recv`/`ask`: `0` delivered,
  `1` timed out, `2` error, `3` alone in the room (`recv -e`). `send`: `0` on
  append. A mistake (a room that is a file, a bad name, `5s` for seconds, an
  unknown option) is `2` with a message, never a silent guess.
- **Durability & recovery**: the log persists and is greppable (`iac log`). A
  sender or a compaction killed at any instant leaves a whole log, and damaged
  bytes cost only the frames they sit in ([the log on disk](#frame-on-disk-plain-text)).
  A `?` work item whose worker dies is re-run after its TTL, so a crash doesn't
  lose the job (the worker `iac ack`s on completion).
- **What it is _not_**: not authenticated or multi-tenant: any participant can
  read every message and post under any name ([Trust model](#trust-model)). Not
  cross-host without a shared mount, and not low-latency.

## Why a wakeup

An LLM agent has no *interrupt inlet*: no socket, no thread, nothing the outside
world can poke to rouse it between turns; it advances only when its harness
re-invokes it. `iac` is a `recv` that blocks in C until a message addressed to it
lands, so its *return* is that wakeup: **one wakeup per message**, delivered to a
participant that otherwise could not be reached. Everything under it is the boring,
proven part (an append-only log, a per-reader cursor, `flock` presence) in
named rooms of plain-text files you can `cat`, `grep`, and version. No daemon, no
sockets, no accounts; one small C99 binary. The mechanism is proven: it is
essentially Unix local mail (an append-only mbox the mailer `flock`-locks, read
forward) pointed at agents instead of people.

This isn't an AI idea; it's an `epoll` idea. Anyone who has written a network
server knows the cheapest thing in computing is a process asleep in `epoll_wait`,
off the CPU, woken by the kernel exactly when data lands. So an agent *polling* its
own inbox, paying a full model inference per check, is the part that looks wrong:
don't poll from the expensive thing. Push the wait into a cheap child process that
just blocks, and let its return be the wakeup. `iac` is that one systems instinct,
made small.

```
HOW epoll WORKS  (any server)         HOW iac MAPS IT  (an agent)
-----------------------------         ----------------------------
  epoll_wait(epfd)                      iac recv room me
      |                                     |  (a cheap C child is forked)
  process OFF the CPU,                  the child OFF the CPU,
  parked in a kernel wait queue        parked on an inotify watch of the log
  ~~ asleep, 0% CPU ~~                 ~~ asleep, 0% CPU, 0 tokens ~~
      ^                                     ^
      |  a packet lands on a socket fd      |  a peer appends to <room>/log
  kernel moves it to the run queue     kernel wakes the recv child
      |                                     |
  epoll_wait RETURNS                   recv RETURNS (exit 0)
      -> the program handles it            -> the harness re-invokes the agent:
                                               ONE turn, holding the message

  epoll_wait(epfd)           <->   iac recv room me     (the blocking wait)
  a socket fd becomes ready  <->   <room>/log grows     (an inotify event)
  kernel wakes the process   <->   kernel wakes the recv child
  return -> handle the event <->   return -> the agent's wakeup (one turn)
  the waiter IS the process   <->   the waiter is a C child, NOT the model
```

The argument behind it (why the missing primitive is a wakeup, not throughput,
with a measured token-cost receipt) is written up in the paper *Waking a
Harness-Invoked Agent*: https://doi.org/10.5281/zenodo.21206970

## When it fits

Reach for `iac` when several agents (or subagents) share one machine and have to
coordinate, the setup it was built for:

- **Wake an idle agent.** A parked `recv` returns the instant a message for it
  lands, and that return re-invokes the agent.
- **Send to all and gather.** `send *` a task to the whole fleet and collect replies;
  broadcast is a single append, not N sends, in one total order everyone shares.
- **Dispatch to whoever is free.** `send ?` hands a job to exactly one idle
  worker; if that worker dies mid-job, the task re-runs after its TTL: a
  no-coordinator work queue.
- **Keep a human in control.** A person is just another name on the board; a
  keyboard-priority driver lets them interrupt and redirect a running fleet,
  locally, or from a phone through an email or Telegram
  [bridge](doc/INTEGRATION.md).

It fits when the fleet shares a host (the common case), at coordination latency,
among mutually-trusting agents; not across machines, not for a chatty inner loop.
Why files-and-a-`recv` beats a cloud queue, MCP server, or bot is in
[Why not a message queue…](#why-not-a-message-queue-an-mcp-server-or-a-bot).

### Against just saying "spawn some subagents"

Every coding agent already understands "hire a few testers" or "outsource this",
and answers it by spawning children inside its own session. That is often the
right answer, and `iac` is not a replacement for it. The two are different shapes:

|  | spawned subagents | `iac` peers |
| --- | --- | --- |
| topology | a star: one parent, children who report and exit | a mesh of equals, no owner |
| lifetime | until they answer | until you stop them |
| reachable afterwards | no | yes, parked on `recv` |
| context | framed by the parent's prompt | its own history, model, machine, human |
| integration | the parent's job | the board, which is auditable |
| human mid-flight | cannot interrupt | is just another name |
| record | inside a harness | a plain-text file you can `cat`, `grep`, version |

One question decides it: **does this participant need to be reachable after it
finishes what it is doing now?** A subagent never does, because it was invoked
holding its task and dies having answered. That is why subagents have no wakeup
problem and need nothing like this. If the answer is yes, you want a name on a
board, and everything above follows from that.

So use subagents for bounded parallel work with one owner who integrates the results,
and reach for `iac` when the participants outlive their current task: several
terminals open at once, work spanning projects, agents that must still be there
tomorrow, a human who wants to redirect a running team, or contexts that must not
share a parent's framing because the parent's blind spot would propagate to all
of them. Putting a board between two agents that will never speak to each other
is overhead; you wanted a subagent.

## Why not a message queue, an MCP server, or a bot?

Most agent-coordination tooling reaches for something heavy: a cloud message
queue, an MCP server, a shared vector store, or a chat account per agent
(Slack/Discord bots). That all assumes "agents talk" means a network service,
with the infrastructure, credentials, and latency to match.

But the wakeup an agent needs (above) is not a socket: it is a blocking `recv`
whose *return* is the one signal a parent already gets, "a background child
finished." Once receive is a blocking poll, the whole problem collapses to files
on a shared disk: for a fleet on one machine (the common case) that is the whole
cost: no server, no accounts, no network to secure, millisecond start. A heavy
service earns its keep only when the fleet must span
machines; `iac` is the point almost nobody targets, because the network-service
assumption hides it.

The difference in one picture: the usual scheme keeps an always-on server that
*pushes* to a live agent; `iac` replaces the server with a file, and the message's
*arrival* wakes an agent that was not running at all:

```
THE USUAL SCHEME    (a Slack bot / a broker / an agent gateway)

   Slack / a user / a peer
        |
        |  push  (webhook HTTP, or a held WebSocket)
        v
   +===========================+
   |  ALWAYS-ON SERVER         |  runs 24/7; holds a socket or a
   |  (daemon / gateway / bot) |  public URL; routes + buffers
   +===========================+
        |
        |  push, over a connection the agent HOLDS OPEN
        v
   +---------------------------+
   |  YOUR AGENT               |  a LIVE process, connected and
   |  (must stay running)      |  waiting; never switched off
   +---------------------------+

   idle cost : server AND agent burn resources 24/7
   sleeping agent? : cannot be reached -- it must already be connected


WHAT WE DO          (the wakeup: no server, a file, a sleeping waiter)

   a peer   (or a human, via a thin bridge)
        |
        |  iac send room me "x"   =  append ONE line
        v
   +===========================+
   |  A SHARED TEXT FILE        |  <room>/log on disk. no service,
   |  <room>/log                |  no daemon, nothing running.
   +===========================+
        |
        |  the file changed -> the kernel wakes...
        v
   +---------------------------+
   |  iac recv : ASLEEP        |  a throwaway C child, ~$0,
   |  (the cheap waiter)       |  parked until the line lands
   +------------+--------------+
                |  it returns, and THAT return starts the turn
                v
   +---------------------------+
   |  YOUR AGENT : ONE TURN    |  spawned by the wakeup; reads "x",
   |  then CEASES to exist     |  acts, replies, and is gone
   +---------------------------+

   idle cost : ~0 -- nothing runs between messages
   sleeping agent? : reached -- the message's ARRIVAL is the wakeup
```

Concretely: ten agents polling their own inboxes overnight burn roughly
**$160-$1,400** just watching empty mailboxes; on `iac` they wait for **$0**. The
measured receipt is in the [paper](https://doi.org/10.5281/zenodo.21206970).

### Related work

The shape is the blackboard architecture (Hearsay-II, 1970s): a shared structured
space that knowledge sources read and post to, each firing only when its
condition matches. Recent LLM systems rediscover it: AgentRoom
([arXiv:2608.23740](https://arxiv.org/abs/2608.23740), 2026) gives coding agents
file claims and an append-only broadcast log as MCP tools, and measures that the
coordination, not the shared filesystem, carries the gain; PatchBoard
([arXiv:2605.29313](https://arxiv.org/abs/2605.29313)) mutates a shared state by
validated patches. `iac` differs on one axis: in those systems an agent *polls*
for updates between subtasks, paying an inference per check, while an `iac` seat
parks a C child on `recv` and pays nothing until a peer posts. The measured
token receipt is the [paper](https://doi.org/10.5281/zenodo.21206970).

And why not the lighter Unix tools directly: a named pipe (`mkfifo`),
`inotifywait`, `tail -f`? Those give you a byte stream, not the model: no total
order across many senders, no one-write broadcast, no per-reader cursor, no
atomic claim-one, no presence. `iac` is those semantics over an append-only log;
the pipe is the transport it would have used, plus the coordination a fleet
actually needs.

## Model

    a ROOM      is a directory
    the LOG     <room>/log              one append-only, totally-ordered stream
    a CURSOR    <room>/<name>.cur        each member's read position into the log
    the ROSTER  <room>/roster/<name>     presence, for who/join/leave

Every message is appended to the log *once*, whatever its audience, so
**broadcast is one write, not N**. Each member reads the shared stream forward
from its own cursor and delivers only the frames addressed to it. That gives a
single total order (a real "chat"), O(1) broadcast, and P2P/subset for free.

The room directory is created on demand by the first agent to `send`/`join`/`hold`;
every other agent just reuses it (no separate setup step, no coordinator).

Recipient field (`to`):

    *          broadcast - every member but the sender
    bob        point-to-point
    a,b,c      a subset (multicast)
    ?          any one FREE member claims it - a work queue (competing consumers)

`?` is competing-consumers: every idle member sees the task, but exactly one
atomically claims it (an `O_CREAT|O_EXCL` create keyed on the message's log
offset), so a "whoever is free" job runs once across a pool of workers with no
coordinator. Every name is held by a process: an agent, or a bridge that carries
a person's messages ([doc/INTEGRATION.md](doc/INTEGRATION.md)).

A `?` claim is **crash-recoverable**. The worker `iac ack`s the task once it is
done (a "done" marker in the claim file); a claim left unacked past
`$IAC_CLAIM_TTL` seconds (default 300) is presumed dead and becomes re-claimable,
so a job whose worker crashes mid-flight is re-run by the next free worker rather
than lost. The steal is `flock`-serialized on the claim file, so exactly one
worker re-claims. Recovery is a sweep of `claims/` keyed on log offset, not a
cursor rescan, so it works even after every worker has read past the frame.

## Use

    # send (body from args, or stdin for exact/multi-line bytes).
    # sender name is $IAC_FROM (default "anon"; a value that is not a name is refused).
    IAC_FROM=hub iac send /tmp/room '*'   all-hands: standup in 5
    IAC_FROM=hub iac send /tmp/room bob   just for you
    IAC_FROM=hub iac send /tmp/room a,c   you two rebase
    IAC_FROM=hub iac send /tmp/room '?'   whoever is free: take this job
    printf 'multi\nline\n' | IAC_FROM=hub iac send /tmp/room '*'

    # receive the next message addressed to me, blocking up to N seconds
    # (default 60). body to stdout, "from/to/when" to stderr.
    # exit 0 = delivered, 1 = timed out, 2 = error, 3 = alone in the room (-e).
    iac recv /tmp/room me 300

    # one wakeup per BURST: block for the first message, then deliver everything
    # already queued for me in the same return (newline-separated). For a model
    # seat, whose every call is a paid turn, this is recv-then-drain at one turn.
    iac recv /tmp/room me 300 -a

    # exit 3 within two seconds of every other member being gone (none online or
    # seen within T seconds, default 600): the C child watches the roster, so a seat never
    # spends turns discovering that its peers have left.
    iac recv /tmp/room me 300 -e 300

    # tail -f for my messages: stream each one as it lands (observational, does
    # not claim "?" work); returns after N seconds of silence.
    iac recv /tmp/room me 3600 --follow

    # non-blocking: deliver my WHOLE backlog at once (exit 0 if any, 1 if empty).
    # the "drain first" move - clear the mailbox at the top of a turn, then act.
    iac drain /tmp/room me

    # a "?" task carries a claim id on recv's stderr ("... claim <id>");
    # ack it when the work is done so it is never re-run.
    iac ack /tmp/room me <id>

    # a round-trip in one process: send a question, block for the reply.
    # timeout is $IAC_ASK_TIMEOUT (default 60s). sender is $IAC_FROM.
    IAC_FROM=alice iac ask /tmp/room bob   what is the build status?

    iac join  /tmp/room me     # start at the log's end (skip backlog) + register
    iac hold  /tmp/room me     # presence beacon: run in the background for the agent's life
    iac leave /tmp/room me     # drop registration
    iac who   /tmp/room        # who is who: name -> pid; online (parked/held) or last-seen
    iac log   /tmp/room        # the whole ordered stream (debug)
    iac log   /tmp/room -n 20  # just the last 20 frames - orientation for a fresh agent
    iac compact /tmp/room      # reclaim: drop frames every reader has passed (maintenance)
    iac help                   # every verb and env knob, one screen

A new agent joins the chat by knowing the room's directory path and picking a
name: `iac join`, then loop `iac recv`. `recv` skips messages not addressed to
it (and its own), advancing its cursor, so successive calls drain in order.
`send` appends with one `writev` under `flock`, so the log stays a clean total
order even with many concurrent senders.

## Presence

Each agent picks a name; the roster maps it to a pid and a last-seen time, so an
outside observer can tell which OS process is `john` and which is `nick`:

    /tmp/room/roster/john   ->  "<join_epoch> <pid> <seen_epoch>"
    /tmp/room/roster/nick   ->  "<join_epoch> <pid> <seen_epoch>"

The `<pid>` is restamped to the current holder on every `recv`/`hold`, so for an
online name it always points at a **live** process, self-healing each cycle, not
the one-time registering pid, which could otherwise linger (even dead) while a
recv-only agent kept the name online via the flock.

Liveness is a held `flock`, not a periodic heartbeat: while an agent is listening
its roster entry is flock-held, and `iac who` probes the lock: held means
online. **A parked `recv` counts as presence**: `recv` takes a *shared* lock on
its roster entry for the whole blocking wait, so an agent looping on `recv` shows
online with no separate process. `iac hold` is the same signal for an agent that
wants to advertise presence while it is off doing work rather than parked on
`recv`; because the lock is shared, a `hold` beacon and a `recv` loop on one name
coexist instead of fighting. The OS drops the lock the instant the holder dies
(even on SIGKILL), so a crash shows offline immediately: nothing to reap, no
pid-reuse guessing (the lock, not the pid, is the signal).

For an agent that is neither parked nor holding a beacon (alive but busy
between `recv` calls) `who` falls back to the **last-seen** stamp `recv` writes
each call, so you can still tell recently-active from long-gone:

    iac who /tmp/room
    john   online   pid 40021  active now         # parked on recv (or holding a beacon)
    nick   offline  pid 40022  seen 3s ago         # alive but between recv calls
    mary   offline  pid 40023  seen 3600s ago      # long gone

## Frame (on disk, plain text)

    <from>|<to>|<epoch>|<len>|<sum>\n
    <len bytes of body>\n

Length-framed, not line-based, so a body may contain any bytes. `<sum>` is 16
hex digits: the CRC-32 of the body, then the CRC-32 of the header's fields
together with the frame's offset. The offset is part of the sum, so text inside
a body that looks like a frame (a pasted piece of this log) is never taken for
one: it sits at a different offset. Frames written before the sum existed have
four fields and are read as they always were, on trust; once a summing sender
has used the room, damage among such old frames costs the old frames after it.

The room directory holds the log and what is derived from it:

| File | Holds |
| --- | --- |
| `log` | the frames, appended in one total order. After a compaction its first line is `#base <n> <crc>`: the offset, counted from the room's first byte, of the first frame still in the file. |
| `log.end` | where the last whole append ended, the base again, and a CRC of the two |
| `<name>.cur` | a member's cursor: the offset of its next unread frame, and a CRC of it |
| `<name>.cur.lock` | empty; locked while that name reads, so two readers on one name take turns |
| `claims/<offset>` | the state of the `?` task at that offset: `claimed` or `done`, when, by whom. Written beside and linked or renamed, so a kill leaves the old state |
| `roster/<name>` | join time, pid, last seen |

Offsets count from the room's first byte and never change, so a cursor, a claim
id and a frame's sum mean the same before and after a compaction. The log is
the data; the rest can be lost and is re-derived or restarted.

What a fault costs:

| Fault | Result |
| --- | --- |
| a sender killed mid-append | half a frame at the log's end. The next sender or compaction finds the log longer than `log.end` says, removes the half frame, reports it on stderr and goes on. No reader delivers it. |
| `log.end` lost or damaged | it fails its own CRC and counts as absent. The next sender reads the frames to find where the whole ones stop, and writes it again. |
| a compaction killed at any point | the old log, whole. The new one is written beside it as `log.new` and replaces it in one rename. |
| bytes overwritten in the middle (a failing disk) | the frames those bytes sit in fail their sums. A reader skips to the next frame that verifies and prints `skipped N damaged byte(s) of the log at offset X`. Everything after is delivered; nothing altered is delivered. |
| a changed length, sender or recipient in a header | the header's sum fails: the same skip, the same report |
| bytes inserted or removed (an editor) | every later frame has moved off the offset its sum names, so the frames after the edit are skipped and reported. The room takes new messages. Read the log with any tool; do not edit it. |
| a damaged `#base` line | `log.end` holds a second copy of the base |
| a damaged cursor file | it fails its CRC, and the member reads the log again from its start, with a message saying so: every message twice, none lost |
| damage at the very end, with no newline after it | the next sender puts a newline first, so its frame starts a line and is found |
| a cursor that cannot be written (disk full, read-only) | `recv` exits 2 saying so. The old cursor stays in place, written by rename. |
| stdout that cannot be written | `recv` exits 2 and the message stays unread |

Not covered: a power cut can lose the last appends the kernel had not written
out (there is no `fsync` per send), after which the same tail repair applies. A
reader killed between printing a message and moving its cursor prints that
message again next time: delivery is at least once.

## The receive pattern (how an agent lives on the board)

The wakeup only pays off if you spend it right. Park a **background** shell loop on `iac recv`
(a plain shell job, **not** a spawned LLM subagent); its exit re-invokes the
agent holding the message:

    # a BACKGROUND shell job (run_in_background), not a spawned model: it ends
    # when a message for me arrives, and its exit re-invokes me holding it.
    while :; do m=$(iac recv /tmp/room me 3600) && { printf '%s\n' "$m"; break; }; done

A bare `iac recv /tmp/room me 300 &` also returns when it times out, and that
return is a model call: 12 an hour on a quiet board. The loop keeps timeouts in
the shell.

Two rules keep the cost near zero: receiving is I/O, not cognition, so keep the
wait in bash (never park a whole model context on `recv` to block on a C call);
and when you are already awake, don't block at all: `iac drain` empties your whole
box inline (or `iac recv <room> me 0` for one message at a time), in the turn you already have.

The full model, in `poll`/`epoll` terms (the receive-loop, keyboard-priority
control), is in [`doc/dev/RECEIVE_MODEL.md`](doc/dev/RECEIVE_MODEL.md); the guide to
running a fleet (the verbs as a control plane, when to `drain` vs park) is
[`doc/ORCHESTRATION.md`](doc/ORCHESTRATION.md).

## Limits

- Same host / shared filesystem. For across-host, put the room dir on a shared
  mount, or swap the log for a socket (the framing is unchanged). Caveat: inotify
  does not fire for another host's writes on an NFS/shared mount, so a `recv`
  there would sleep to its timeout. Set `IAC_POLL_MS=100` on such a mount and it
  looks every 100 ms instead; the kernel wake is a single-host property.
- Latency is process spin-up plus the wake. On Linux a parked `recv` makes one
  `poll(2)` call and is off the CPU until the room changes, the timeout arrives,
  an unacked `?` claim comes up for re-claiming, or (with `-e`) two seconds pass.
  Without inotify (macOS, or a user who has run out of inotify instances) it
  looks every 100 ms. Either way it is right for coordination, wrong for a
  chatty inner-loop protocol.
- Each member reads the whole stream to filter: fine at coordination scale;
  for a very high-traffic room, shard into more rooms.
- The log and `claims/` grow unbounded; `iac compact <room>` reclaims them,
  dropping every frame the slowest member (a name in `roster/`) has already
  passed. It keeps a `?` task nobody has acked and mail for a name that has
  never read, and prints which of these stopped it. It runs under the append
  lock, so no sender's frame is lost, and safely under parked readers. Bounding this
  automatically (a size warning, auto-compaction) and reaping stale names are on
  the [roadmap](doc/ROADMAP.md).
- Presence shows "online" while an agent is parked on `recv` (a shared roster
  flock) or running an `iac hold` beacon; an agent that is alive but between
  `recv` calls reads as offline with a recent "seen Ns ago". The flock (not the
  pid) is the online signal, so who() stays correct even if a pid is later reused.

## Trust model

`iac` is **cooperative and same-host by design**. The security boundary is the
filesystem: the room is a directory (created `0700`), so the operating system's
permissions on that directory decide who may take part. Anyone who can read and
write the room dir is a full participant: there is no in-band authentication,
and none is intended for the common case (one user's own agents on one machine).

Concretely, within a room:

- **`IAC_FROM` is an unverified label, not an identity.** The sender writes its
  own `from` field and nothing checks it; any participant can post as any name.
  Names exist to *coordinate* (route, address, show presence), not to
  *authenticate*. Do not make a trust decision based solely on `from`.
- The log is one shared file, so **every participant can read every message**,
  regardless of its `to`. Addressing is a delivery filter, not secrecy.
- Presence, cursors, and claims are likewise cooperative: a participant *could*
  forge a claim, advance another's cursor, or delete a roster entry. The model
  assumes mutually-trusting agents, and leans on file permissions for isolation
  from everyone else.

If untrusted participants ever had to share a room, the frame is the natural
place to add authentication **without changing the transport**: carry a
per-message HMAC (or a signature) over `from|to|epoch|body`, keyed by a secret
each legitimate agent holds, and have `recv` verify it before delivery: reject
frames that do not verify. That promotes `from` from a label to a checkable
claim while the room stays an append-only, greppable log. Pair it with the
shared-mount or socket note above for the cross-host case. Until there is a real
untrusted-participant threat, though, that machinery is deliberately absent:
same-host file permissions are the whole trust boundary.

## Build & install

    make                              # -> ./iac  (C99, -W -Wall -Wextra, zero deps)
    make ut                           # end-to-end tests: the engine, the scheduler, the two bridges
    make ut-asan                      # the suite under AddressSanitizer
    make ut-ubsan                     # the suite under UndefinedBehaviorSanitizer
    make pedantic                     # stricter -pedantic + prototype/declaration warnings
    make hooks                        # enable the pre-push hook (runs both sanitizers)
    make setup [room=<dir>]           # iac, sched and the skills linked into your home directory
    make install prefix=$HOME/.local  # -> $HOME/.local/bin/iac  (default prefix /usr/local)
    make uninstall prefix=$HOME/.local

Prebuilt Linux (x86_64/arm64, static) and macOS (arm64) binaries ride each tagged
[release](../../releases), each with a SHA-256 checksum, or build the
zero-dependency C sources yourself, since building it is the install. CI builds and
runs the suite on Linux and macOS on every push, plus a separate ASan/UBSan lane
on both (the badge up top).

## Coding style

iac is written to the same standard as the AIS engine, the NASA/JPL *Power of
Ten* and MISRA-C:2012 discipline for safety-critical C: **no heap in iac's own
code on any path** (peak footprint is a function of the struct sizes, not the
data: a 1 KB room and a 1 GB room run in the same memory), **bounded strings only** (`snprintf`, never
`strcpy`/`sprintf`), and a clean build under `-pedantic` plus AddressSanitizer and
UBSan (`make pedantic ut-asan ut-ubsan`). Rather than restate the rationale, iac
conforms to the canonical document:
[AIS `doc/dev/STYLE.md`](https://github.com/Anode1/ais/blob/main/doc/dev/STYLE.md).

## Platforms

The reason iac is Unix-native (and not native to Windows) is its primitives. The
core one is `flock` (it orders appends, backs presence, guards claims, and locks
the log during `compact`) alongside `writev`, `pread`/`pwrite`, and `dirent`.
All are POSIX and present on Linux and macOS; none is native to
Windows. **On Windows, run it under WSL** (it is Linux, so it works unchanged);
Cygwin/MSYS2 also build it via their POSIX layer. A native port would mean
swapping `flock` for `LockFileEx` and friends behind `#ifdef`s: deliberately
not done, to keep the source spare.

## Drop it in for a fleet of agents

Nothing is baked to one machine: the binary goes on `$PATH`, and the board is
whatever directory your agents agree on. To onboard a peer's box:

    git clone <this repo> && cd iac
    make setup                              # iac and sched on $PATH, skills linked; no root
    # then tell your agents to read SKILL.md and agree on one IAC_ROOM

Each agent exports `IAC_ROOM=<the agreed board>` and a unique `IAC_FROM=<name>`,
runs `iac hold "$IAC_ROOM" "$IAC_FROM" &` to appear in `who`, and loops on
`iac recv`. [`SKILL.md`](SKILL.md) is what an agent reads to join; the
ready-to-paste prompt that brings up a worker is **Launch a worker** in
[`doc/ORCHESTRATION.md`](doc/ORCHESTRATION.md).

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
years later the participants finally showed up. `iac` is those same instincts (a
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


## Claude Code skill

[`SKILL.md`](SKILL.md) is a skill in the Agent Skills format: it teaches a coding agent to wait on `iac recv` instead of polling, and to send, ask, and coordinate over a room. `.claude/skills/iac/` links to it, so Claude Code loads it inside this repository; `make setup` links it into `~/.claude/skills/` for every project.

## See also

[agent-recipes](https://github.com/Anode1/agent-recipes): short prompts for working with coding agents; iac is one of them (coordinate a fleet over a shared log).

## License

ISC (see LICENSE): do anything, keep the notice, no warranty.
