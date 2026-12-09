# iac -- roadmap

Genuine future work only; what already ships is in the [README](../README.md).
Small in keeping with the tool -- each item is a bounded change to the C engine.

## Bound the log's growth (rotation / feedback)

Today the log and `claims/` grow without limit. `iac compact <room>` reclaims
them, but only when run **by hand**, and only up to the slowest reader's cursor
(`keep = min` over every `<name>.cur`), so a single stale reader pins the whole
log. Two additions would keep the disk safe:

- **Size feedback (cheap, do first).** When the log crosses a threshold (env
  `IAC_LOG_WARN`, e.g. 64 MiB), have `send`/`recv` print a one-line warning to
  stderr so the operator notices *before* the disk fills. No behavior change --
  just a nudge to run `compact` (or reap, below).
- **Automatic compaction.** Opportunistically run the compact sweep from `send`
  once the log exceeds a threshold **and** every registered cursor has advanced,
  so routine use reclaims space with no cron job. (A literal "rotate to `log.1`"
  does not fit: cursors and claims are keyed on *absolute* offset, so rolling the
  file means re-keying them -- which is exactly what `compact` already does, in
  place.)

A hard bound that survives a *stale* reader needs the cleanup below (or an
explicit "drop oldest, warn" mode): compaction alone cannot pass a cursor that
never advances.

## Clean up old names (stale roster + orphaned cursors)

A member that left or died leaves its `roster/<name>` entry and its `<name>.cur`
cursor behind **forever**: `who` lists it as long-offline, and -- worse -- that
stale cursor pins `compact`, blocking the log bound above. Add a reap:

- `iac gc <room>` (or fold it into `compact`): drop `roster/<name>` and
  `<name>.cur` for any name that is **not** flock-held (offline) **and** whose
  last-seen is older than `IAC_STALE_TTL` (e.g. 24h). Stay conservative -- never
  reap an online member, never one seen recently -- so an idle-but-alive agent is
  not evicted.
- With dead readers reaped, automatic compaction can actually reclaim, and `who`
  stays a live roster instead of a graveyard.

The two are one story: **bounded logs need dead readers cleared out of the way.**
Ship the size warning first (safe, immediately useful), then the reap, then let
`send` compact opportunistically once nothing stale is pinning the log.

## Possible goal outside the engine: schedule by free speech

Not a change to the C engine, and not planned work: a direction that the time
bridge ([`time/time_bridge.sh`](../time/time_bridge.sh)) makes reachable.

A person says or types "every Friday at five send me the week's summary" and a
task exists. Two steps, the first already works:

- **Through an agent with the skill.** `time/skills/iac-time/SKILL.md` teaches an agent to turn such
  a sentence into `time_bridge.sh add`. This covers anyone already talking to a
  command-line agent.
- **Through an MCP server.** Offer the bridge's verbs as MCP tools over the same
  task files. Then any MCP client can schedule, including desktop and voice front
  ends whose users never open a terminal, and the tasks stay plain files that no
  vendor owns. The server runs no agent: the client's agent hears the sentence
  and decides what to call, and the server answers one verb per tool call.

Design rules for the second step, taken from an MCP interface the author built
over a web application's API, where they held up in use:

| Rule | Here |
| --- | --- |
| A tool is one existing verb | `list`, `add`, `remove`, `run` map to the script's verbs; a new tool is a table row, with no logic of its own |
| Scope only subtracts | A read scope offers `list` and the run history; a write scope adds `add` and `remove`. A voice assistant that only reports gets read |
| The agent proposes, a person approves | A task that spends (an `offline:` agent run) or runs a `check:` command is written as proposed and does not fire until a person approves it from the terminal. A newer proposal for the same name replaces the earlier one. This also covers a misheard sentence |
| An unknown argument is refused | A schedule or field the tool does not have is an error, so an invented option cannot read as applied |
| Notes from the owner reach every agent | A plain file of standing rules ("nothing before 08:00", "summaries go to email") is handed to the agent on connect, after the tool descriptions, which win where the two disagree |

Open question: how a person with no agent parked on the board receives the
result. The `offline:` header plus a messenger bridge is the likely answer.
