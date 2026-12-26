# iac reference: the model, the verbs, the files, the limits

What `iac` is and how to install it is in the [README](../README.md); why it is built this way is in [WHY.md](WHY.md).

| Section | Holds |
| --- | --- |
| [Model](#model) | room, log, cursor, roster; the four kinds of recipient; `?` claims |
| [Use](#use) | every verb, with its exit codes |
| [The receive pattern](#the-receive-pattern-how-an-agent-lives-on-the-board) | how an agent waits at no cost |
| [Presence](#presence) | what `who` reports and why it can be believed |
| [Frame](#frame-on-disk-plain-text) | the log's format, the room's files, what each fault costs |
| [Limits](#limits) | where it does not fit |
| [Trust model](#trust-model) | who can read and write what |
| [Build](#build) | make targets, release binaries, platforms, coding style |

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
atomically claims it (a claim file written beside and placed with `link(2)`,
named by the message's log offset), so a "whoever is free" job runs once across a
pool of workers with no coordinator. Every name is held by a process: an agent, or
a bridge that carries a person's messages ([INTEGRATION.md](INTEGRATION.md)).

A `?` claim is **crash-recoverable**. The worker `iac ack`s the task once it is
done (a "done" marker in the claim file); a claim left unacked past
`$IAC_CLAIM_TTL` seconds (default 300) is presumed dead and becomes re-claimable,
so a job whose worker crashes mid-flight is re-run rather than lost: the next
`recv` in the room takes it, which may be the same worker's (`drain` does not).
The steal is `flock`-serialized on the claim file, so exactly one worker re-claims. Recovery is a sweep of `claims/` keyed on log offset, not a
cursor rescan, so it works even after every worker has read past the frame.

A task gets `$IAC_CLAIM_TRIES` claims (default 3: each one is a whole run by an
agent). When the last one expires unacked the task is `dead`: it is not
delivered again, compaction keeps it, and any member's `iac ack` closes it.

A task that takes longer than the TTL is delivered again while its first worker
still runs, and after the third claim expires it is dead. The worker on a long
task says it is alive, more often than the TTL:

    iac renew /tmp/room me <id>     # restart this claim's clock

or every member runs with `IAC_CLAIM_TTL` above the longest task. The room
stores neither setting: each process reads `IAC_CLAIM_TTL` and
`IAC_CLAIM_TRIES` from its own environment, and two members with different
values disagree about which claims have expired.

`iac tasks <room>` lists the `?` tasks, oldest first, one line each:

    <id> <state> <holder or -> <seconds since>s <claims made> <sender>: <first line, up to 60 bytes>

`<state>` is `pending` (no worker has taken it), `claimed`, `expired` (unacked
past the TTL: the next `recv` takes it), `dead`, `done`, or `damaged` (its
body is not whole).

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

    # a "?" task carries a claim id on recv's stderr ("... claim <id>", and
    # "... try 2 of 3 claim <id>" when an earlier claim on it expired);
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

Each agent exports `IAC_ROOM=<the agreed board>` and a unique `IAC_FROM=<name>`,
runs `iac hold "$IAC_ROOM" "$IAC_FROM" &` to appear in `who`, and loops on
`iac recv`. The prompt that brings up a worker is **Launch a worker** in
[`ORCHESTRATION.md`](ORCHESTRATION.md).

## The receive pattern (how an agent lives on the board)

The wakeup only pays off if you spend it right. Park a **background** shell loop on `iac recv`
(a plain shell job, **not** a spawned LLM subagent); its exit re-invokes the
agent holding the message:

    # a BACKGROUND shell job (run_in_background), not a spawned model: it ends
    # when a message for me arrives or on an error, and its exit re-invokes me.
    while m=$(iac recv /tmp/room me 3600); r=$?; [ $r -eq 1 ]; do :; done; [ $r -eq 0 ] && printf '%s\n' "$m"

A bare `iac recv /tmp/room me 300 &` also returns when it times out, and that
return is a model call: 12 an hour on a quiet board. The loop keeps timeouts in
the shell.

Two rules keep the cost near zero: receiving is I/O, not cognition, so keep the
wait in bash (never park a whole model context on `recv` to block on a C call);
and when you are already awake, don't block at all: `iac drain` empties your whole
box inline (or `iac recv <room> me 0` for one message at a time), in the turn you already have.

The full model, in `poll`/`epoll` terms (the receive-loop, keyboard-priority
control), is in [`doc/dev/RECEIVE_MODEL.md`](dev/RECEIVE_MODEL.md); the guide to
running a fleet (the verbs as a control plane, when to `drain` vs park) is
[`doc/ORCHESTRATION.md`](ORCHESTRATION.md).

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
| `claims/<offset>` | the state of the `?` task at that offset: `claimed`, `done` or `dead`, when, by whom, and the claims made so far (a line without that count has one). Written beside and linked or renamed, so a kill leaves the old state |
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
  the [roadmap](ROADMAP.md).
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

## Build

    make                              # -> ./iac  (C99, -W -Wall -Wextra, zero deps)
    make ut                           # end-to-end tests: the engine, the scheduler, the two bridges
    make ut-asan                      # the suite under AddressSanitizer
    make ut-ubsan                     # the suite under UndefinedBehaviorSanitizer
    make pedantic                     # stricter -pedantic + prototype/declaration warnings
    make hooks                        # enable the pre-push hook (runs both sanitizers)
    make setup [room=<dir>]           # iac, sched and the skills linked into your home directory
    make install prefix=$HOME/.local  # -> $HOME/.local/bin/iac  (default prefix /usr/local)
    make uninstall prefix=$HOME/.local

Prebuilt Linux (x86_64/arm64, static) and macOS (arm64, x86_64) binaries ride each tagged
[release](https://github.com/Anode1/iac/releases), each with a SHA-256 checksum, or build the
zero-dependency C sources yourself, since building it is the install. CI builds and
runs the suite on Linux and macOS on every push, plus a separate ASan/UBSan lane
on both (the badge up top).

### Platforms

The reason iac is Unix-native (and not native to Windows) is its primitives. The
core one is `flock` (it orders appends, backs presence, guards claims, and locks
the log during `compact`) alongside `writev`, `pread`/`pwrite`, and `dirent`.
All are POSIX and present on Linux and macOS; none is native to
Windows. **On Windows, run it under WSL** (it is Linux, so it works unchanged);
Cygwin/MSYS2 also build it via their POSIX layer. A native port would mean
swapping `flock` for `LockFileEx` and friends behind `#ifdef`s: deliberately
not done, to keep the source spare.

### Coding style

iac is written to the same standard as the AIS engine, the NASA/JPL *Power of
Ten* and MISRA-C:2012 discipline for safety-critical C: **no heap in iac's own
code on any path** (peak footprint is a function of the struct sizes, not the
data: a 1 KB room and a 1 GB room run in the same memory), **bounded strings only** (`snprintf`, never
`strcpy`/`sprintf`), and a clean build under `-pedantic` plus AddressSanitizer and
UBSan (`make pedantic ut-asan ut-ubsan`). Rather than restate the rationale, iac
conforms to the canonical document:
[AIS `doc/dev/STYLE.md`](https://github.com/Anode1/ais/blob/main/doc/dev/STYLE.md).
