# Render nodes are reached over one TCP connection, local or remote, and `umbra render` forks its own

Revised by docs/adr/0057-the-protocol-has-no-version-of-its-own.md: the
handshake checks the build alone, the protocol having no version.
Revised by docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md:
T no longer depends on where a render node connected from, and
`--film-interval` is gone; the coordinator chooses each render node's T
from what its films cost, and sends it with each block.

The command `umbra render-node` this ADR introduces is now `umbra join`.

This decision revises docs/adr/0022-remote-devices-are-reached-over-tcp.md:
there are no remote devices any more, only render nodes, each reached over
one TCP connection, on the coordinator's machine as on another, and no
scene crosses it. It revises
docs/adr/0024-workers-find-their-coordinator-by-mdns.md: render nodes take
the workers' place, a render node on the coordinator's machine connects
over the loopback, and a render node joins at any time without a snapshot,
once the coordinator has checked that the stage it opened is its own.
What both ADRs decide of the network stands: TCP on a trusted network,
the handshake's protocol version and build
(docs/adr/0031-a-cluster-runs-one-build-of-umbra.md), and mDNS to find the
coordinator of a named cluster.

## One render, one shape

`umbra render` is always a coordinator
(docs/adr/0035-only-the-render-node-renders.md). On one machine, it
renders with a render node of its own: it forks, and the child runs the
entry point `umbra render-node` runs, given the coordinator's loopback
endpoint instead of a cluster to search. The two are two processes; they
share no memory, and a partial film crosses the loopback as it would cross
a network. So a local render and a cluster render run the same code over
the same transport, and what a cluster does, a laptop tests.

`--devices` names the child's devices. `--devices=none` forks none, and
the coordinator renders only with the render nodes that join it: without
`--cluster` none can, so that is a usage error at start, before the stage
is opened.

## The fork comes first

A child forked from a process with threads may call only async-signal-safe
functions until it execs: a lock another thread held at the fork stays held
in the child (POSIX, `fork()`). oneTBB, OpenUSD and CUDA start threads and
take locks as they initialize. So `umbra render` forks, without `execve`,
right after it has read its arguments and opened the sockets it listens on,
before it starts oneTBB or touches any library; each process then
initializes its own. Without `execve`, the child needs no command line of
its own: it inherits what the parent read, `-q` and `UMBRA_LOG` included,
and the environment umbra requires.

## The child obeys its connection, not the terminal

A terminal sends SIGINT, SIGTERM and SIGTSTP to its whole foreground
process group, the child included. The child ignores them: the coordinator
alone decides whether the run cancels or suspends
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md), and asks the child
to leave (`kStop`) as it asks every remote render node, with no shortcut.
The child ends when its connection closes; the coordinator reaps it. A
child that dies is a render node lost, nothing more. It writes to the
inherited stderr what a standalone render node writes, each line in one
write, so the two processes' lines never mix within a line; it shows no
progress, which the coordinator shows on the same terminal.

## One connection, local or remote

ADR 0022's control and data pair becomes one connection per render node:
the films are authorized and sent in chunks, so block requests and
heartbeats cross between two chunks and never wait behind a film
(`include/umbra/remote/protocol.h`). The connection carries the run, the
blocks and the films; no change set, no snapshot and no device state. One
thing of the scene does cross it, toward the coordinator: a render node's
commit of a frame (`kCommitted`) carries, besides each device's fit, each
product's view of the frame, its worldToCamera, worldToNDC and file pixel
aspect ratio, which only a camera model gives and the coordinator, holding
none, writes into the product's file
(docs/adr/0035-only-the-render-node-renders.md). It is a few matrices per
product and frame, not a message of its own.

## The loopback

The coordinator always accepts connections on 127.0.0.1: without
`--cluster` there alone, at a port the system chooses; with `--interface`,
on a second socket at the announced port; on every address otherwise,
which holds the loopback. A render node that finds by mDNS a coordinator
at one of its own machine's addresses connects to 127.0.0.1 instead. So
the child of the fork and a render node started by hand beside the
coordinator both join over the loopback, and both are given the loopback's
T.

T, how often a render node sends a partial film, is the coordinator's to
give, by where each render node connected from: 1 s over the loopback,
where a film costs little and a short T keeps the display and the
checkpoint close behind the render, and 30 s over a network, where it
does not. `--film-interval=<loopback>,<network>` sets both; one value sets
both alike.

## Joining without a snapshot

ADR 0024's late worker received a snapshot of the stage. A render node
receives the run instead, opens the stage itself by the same path, and
syncs the frame in progress straight from the load. The coordinator
accepts it only when the stage it opened is its own: the digest of each
layer it used, and of the color configuration. Otherwise it refuses it,
saying what differs.

## Considered options

- **An in-process render node**, on threads beside the coordinator. It
  would share the coordinator's memory, run other code than a cluster's,
  and leave the transport untested on one machine.
- **Re-executing umbra for the child**, `execve` with a command line of
  its own. It frees the fork from the threads rule, but needs the child's
  command line built from the parent's, and the binary's path, which
  `/proc/self/exe` gives only on Linux; nothing the child needs is missing
  once the fork precedes every thread.
- **Shared memory for the local films.** A film is a few megabytes every
  second over the loopback; copying it costs less than a second code path.
- **The child handling signals itself.** Two processes would act on one
  key press, and could disagree on whether the run is suspended.

## Consequences

- `umbra worker` is removed, with no alias: `umbra render-node` replaces
  it.
- `apps/umbra` has tests at last, end to end, which run the executable:
  `tests/end_to_end/`.
- A render on one machine pays for a fork, a TCP connection and a copy of
  each film over the loopback; it no longer overlaps frames
  (docs/adr/0036-frames-render-one-after-another.md).
