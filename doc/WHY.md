# Why iac: the argument, the alternatives, the lineage

What `iac` is and how to install it is in the [README](../README.md); every verb and file is in [REFERENCE.md](REFERENCE.md).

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
  [bridge](INTEGRATION.md).

It fits when the fleet shares a host (the common case), at coordination latency,
among mutually-trusting agents; not across machines, not for a chatty inner loop.
Why files and a `recv` fit better than a cloud queue, an MCP server or a bot is
[below](#why-not-a-message-queue-an-mcp-server-or-a-bot).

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
service earns its keep only when the fleet must span machines.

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

Concretely: five agents parked eight hours, each polling a 50k-token context
every 30 s, bill about $49 with a warm prompt cache and $479 without one; on
`iac` they wait for $0 ([BENCHMARKS.md](dev/BENCHMARKS.md)).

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

<img src="../screenshots/bigus-bigus-1998-constructing-intelligent-agents-with-java.jpg" alt="Joseph P. Bigus and Jennifer Bigus, Constructing Intelligent Agents with Java (Wiley, 1998)" width="240">

*Joseph P. Bigus & Jennifer Bigus, Constructing Intelligent Agents with Java (Wiley, 1998): a period marker for the Java-agents pursuit above.*
