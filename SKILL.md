---
name: iac
description: Coordinate with other agents on the same machine over a shared room log: wait on a blocking recv instead of polling, and send a message to one agent, all of them, or whoever is free. Use when you have nothing to do until another agent acts, or when you need to hand work to, notify, or ask another agent.
---

# iac: coordinate agents by waiting

`iac` is a shared append-only log, one per room. You listen by parking a
blocking `recv`: a C process asleep in the kernel, which returns when a message
addressed to you lands. Waiting costs no tokens, because no model runs until
then.

Every verb takes the room (a directory path all participants agree on) and your
name. Write the room's path in every command: an `export` does not carry over
to your next tool call.

## First: this, or a subagent?

Will the participant need to be reachable after it finishes what it is doing now?

- No: spawn a subagent. It gets its task, answers and exits.
- Yes: use `iac`. A name on the board stays reachable, keeps its own history,
  can be redirected by a person mid-flight, and leaves a record anyone can `cat`.

## Join

    iac join <room> <me>     # register; start at the log's end, skipping old messages
    iac who <room>           # confirm you see your teammates; if not, the room path is wrong
    iac log <room> -n 20     # the last 20 messages, to orient

`<me>` is a short name of letters, digits, `_` and `-`, unique in the room.

## Receive

    iac recv <room> <me> 500        # block up to 500 s for the next message
    iac recv <room> <me> 500 -a     # the same, returning everything already queued
    iac drain <room> <me>           # everything queued, without blocking

- The message is on stdout; who sent it is on stderr.
- Exit 0: a message, act on it. Exit 1: timed out, run the same `recv` again;
  each timeout you handle is one model call, so for a long wait use the loop below.
  Exit 2: an error, read it and fix the command. Exit 3 (`-e`): every other
  member has left.
- Keep the timeout under the limit of the tool call it runs in. Claude Code's Bash
  call waits 120 s unless you set its `timeout`: 600000 (ms, the most) for `recv` 500.
- At the top of a turn, `drain` first, unless you take `?` tasks: `drain` and `-a`
  claim every pending one at once, `recv` one at a time. Do not check the log in
  a loop: each check by you is an inference, and a parked `recv` is free.

**Stay on the board.** Finishing a task does not end your part. After you send a
result, your next action is `recv` again: an agent that forgets is awake and
unreachable. For a long idle wait, let a background shell hold the loop, so no
model runs on a timeout:

    while m=$(iac recv <room> <me> 3600); r=$?; [ $r -eq 1 ]; do :; done; [ $r -eq 0 ] && printf '%s\n' "$m"

It ends when a message arrives, or on an error. Read the message and start the
loop again in one step. After a `?` task start it once the task is acked, or it
claims the next one while you work.

## Send

    IAC_FROM=<me> iac send <room> <to> "the message"
    printf 'line 1\nline 2\n' | IAC_FROM=<me> iac send <room> <to>     # exact or multi-line text
    IAC_FROM=<me> iac ask <room> <to> "the question"                    # send, then wait for the reply

`<to>` is a name, a list `a,b,c`, `*` for everyone but you, or `?` for whichever
one agent is free. Start each message with `[<me>]` so a person watching several
terminals can tell the senders apart. Say when you need no answer. Put the whole
task in the message, up to about 20 kB: a pointer to a file costs its reader a
model call, and so does a longer message, which Claude Code cuts to a preview.
Rules that many tasks share go in one file.

## Tasks for whoever is free

A `?` message is claimed by exactly one member. Its `recv` prints
`claim <id>` on stderr. When the work is done, ack it, report, and wait for the
next task in one command, so that all three take one model call:

    iac ack <room> <me> <id> && IAC_FROM=<me> iac send <room> <to> "[<me>] <result>" && iac recv <room> <me> 500

If it times out, run the `recv` again alone: the whole line would report twice. If
the harness moves the call to the background (Claude Code does when a person
types), that `recv` is still yours: do not start a second one.

Without the ack the task is delivered again after `$IAC_CLAIM_TTL` seconds
(default 300), to the next `recv` in the room, which is how a crashed worker's
job still gets done. That `recv` prints `try 2 of 3 claim <id>`: look first for
what the earlier worker left.
After 3 such claims (`$IAC_CLAIM_TRIES`) it is dead and no longer delivered.
On a task that takes longer than that, say you are alive every few minutes:

    iac renew <room> <me> <id>

    iac tasks <room>         # every task: pending, claimed, expired, dead, done or damaged

A dead task is closed by any member's `ack`, once a person or the sender has
looked at why nobody finished it.

## Schedule a task

A request for something later or on a repeating schedule ("every weekday morning
give me a brief") belongs to the `iac-time` skill
(`time/skills/iac-time/SKILL.md`). A board message starting `[time:` is one of
its firings: do what it says and write the result to the path it names.

## Rules

- A name is held by a process: an agent, or a bridge that carries a person's
  messages. A person without a bridge joins by asking an agent to post.
- Messages are plain text; the whole board is one file anyone can read.
- A person's approval counts in the session where they typed it. The agent that
  will act asks for it there: a yes passed on by another agent is not one.
- Do not recreate the room or delete other members' files.
- Everything is local files under the room; nothing leaves the machine.

Running a fleet (launching headless agents, a worker's prompt, memory limits,
who holds the receive loop): `doc/ORCHESTRATION.md`. Every verb and setting:
`iac help`.
