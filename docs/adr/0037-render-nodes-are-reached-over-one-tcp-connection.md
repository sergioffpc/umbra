# Render nodes are reached over one TCP connection, local or remote, and `umbra render` forks its own

Revised by docs/adr/0057-the-protocol-has-no-version-of-its-own.md: the
handshake checks the build alone, since the protocol has no version.
Revised by docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md:
T no longer depends on where a render node connected from, and
`--film-interval` is gone. The coordinator chooses each render node's T
from what its films cost, and sends it with each block.

The command `umbra render-node` this ADR introduces is now `umbra join`.

This decision revises docs/adr/0022-remote-devices-are-reached-over-tcp.md.
There are no remote devices any more, only render nodes. Each render node
is reached over one TCP connection, on the coordinator's machine as on
another. No scene crosses that connection.

It revises docs/adr/0024-workers-find-their-coordinator-by-mdns.md:

- render nodes take the workers' place;
- a render node on the coordinator's machine connects over the loopback;
- a render node joins at any time without a snapshot, once the coordinator
  has checked that the stage it opened is the coordinator's own.

What both ADRs decide of the network stands:

- TCP on a trusted network;
- the handshake's protocol version and build
  (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md);
- mDNS to find the coordinator of a named cluster.

## One render, one shape

`umbra render` is always a coordinator
(docs/adr/0035-only-the-render-node-renders.md). On one machine, it
renders with a render node of its own. It forks, and the child runs the
entry point that `umbra render-node` runs. The child is given the
coordinator's loopback endpoint instead of a cluster to search. The two
are two processes, and they share no memory. A partial film crosses the
loopback as it would cross a network. So a local render and a cluster
render run the same code over the same transport. What a cluster does, a
laptop tests.

`--devices` names the child's devices. `--devices=none` forks no child.
The coordinator then renders only with the render nodes that join it.
Without `--cluster`, none can join. So that is a usage error at start,
before the stage is opened.

## The fork comes first

A child forked from a process with threads may call only async-signal-safe
functions until it execs. A lock another thread held at the fork stays
held in the child (POSIX, `fork()`). oneTBB, OpenUSD and CUDA start
threads and take locks as they initialize. So `umbra render` forks early,
without `execve`. It forks right after it has read its arguments and
opened the sockets it listens on. That is before it starts oneTBB or
touches any library. Each process then initializes its own libraries.
Without `execve`, the child needs no command line of its own. It inherits
what the parent read, `-q` and `UMBRA_LOG` included, and the environment
umbra requires.

## The child obeys its connection, not the terminal

A terminal sends SIGINT, SIGTERM and SIGTSTP to its whole foreground
process group, the child included. The child ignores them. The coordinator
alone decides whether the run cancels or suspends
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). The coordinator
asks the child to leave (`kStop`) as it asks every remote render node,
with no shortcut. The child ends when its connection closes, and the
coordinator reaps it. A child that dies is a render node lost, nothing
more.

The child writes on its stderr what a standalone render node writes. It
writes each line in one write, so the two processes' lines never mix
within a line. The child shows no progress: the coordinator shows it. The
child's stderr is the one it inherits, unless the coordinator draws its
progress on a terminal, as the next section says.

## On a terminal, the coordinator relays the child's stderr

The child does not write on the terminal while the coordinator draws its
progress there. The machine's lines under the progress line
(docs/adr/0074-the-progress-shows-the-machines-io.md) make a block of several
lines. A line that the child wrote under that block would move the cursor, and
the coordinator's next redraw would land one line low. So, when the
coordinator draws its progress on a terminal, the child's stderr is a pipe
opened before the fork. A thread of the coordinator relays it, and writes each
whole line above the progress lines. Off a terminal and with `-q`, the child
writes to the stderr that it inherits. Two choices follow from the pipe:

- The child's SIGQUIT report goes to the terminal itself, which the child
  keeps open. Ctrl-\ ends the coordinator too, so no one relays then. The
  child first waits five seconds at most for the coordinator to end, so
  the two reports do not mix. Its crash report and its SIGUSR1 report take
  the pipe.
- The child ignores SIGPIPE. A coordinator that dies first leaves a pipe
  with no reader. The child's writes then fail and are dropped, and the
  child ends on its lost connection as before.

Carrying the child's diagnostics over the protocol was the other way
considered. It would also serve render nodes on other machines. It was
left out: a library that writes on stderr by itself would bypass it, and
so would the reports written from a signal handler.

## One connection, local or remote

ADR 0022's control and data pair becomes one connection per render node.
The films are authorized and sent in chunks. So block requests and
heartbeats cross between two chunks, and never wait behind a film
(`include/umbra/remote/protocol.h`). The connection carries the run, the
blocks and the films. It carries no change set, no snapshot and no device
state.

One thing of the scene does cross the connection, toward the coordinator.
A render node's commit of a frame (`kCommitted`) carries each device's
fit. It also carries each product's view of the frame: its worldToCamera,
worldToNDC and file pixel aspect ratio. Only a camera model gives these,
and the coordinator holds none. The coordinator writes them into the
product's file (docs/adr/0035-only-the-render-node-renders.md). They are a
few matrices per product and frame, not a message of their own.

## The loopback

The coordinator always accepts connections on 127.0.0.1:

- without `--cluster`, there alone, at a port the system chooses;
- with `--interface`, on a second socket at the announced port;
- otherwise, on every address, which includes the loopback.

A render node may find by mDNS a coordinator at one of its own machine's
addresses. It then connects to 127.0.0.1 instead. So two render nodes join
over the loopback: the child of the fork, and a render node started by
hand beside the coordinator. Both are given the loopback's T.

T is how often a render node sends a partial film. The coordinator gives
T, by where each render node connected from:

- 1 s over the loopback, where a film costs little. A short T keeps the
  display and the checkpoint close behind the render.
- 30 s over a network, where a film does not cost little.

`--film-interval=<loopback>,<network>` sets both. One value sets both
alike.

## Joining without a snapshot

ADR 0024's late worker received a snapshot of the stage. A render node
receives the run instead. It opens the stage itself by the same path, and
syncs the frame in progress straight from the load. The coordinator
accepts the render node only when the stage it opened is the
coordinator's own. That means the digest of each layer it used, and of
the color configuration. Otherwise the coordinator refuses it, and says
what differs.

## Considered options

- **An in-process render node**, on threads beside the coordinator. It
  would share the coordinator's memory and run other code than a
  cluster's. It would leave the transport untested on one machine.
- **Re-executing umbra for the child**, `execve` with a command line of
  its own. It frees the fork from the threads rule. But it needs the
  child's command line built from the parent's. It also needs the binary's
  path, which `/proc/self/exe` gives only on Linux. Nothing the child needs
  is missing once the fork precedes every thread.
- **Shared memory for the local films.** A film is a few megabytes every
  second over the loopback. Copying it costs less than a second code path.
- **The child handling signals itself.** Two processes would act on one
  key press. They could disagree on whether the run is suspended.

## Consequences

- `umbra worker` is removed, with no alias: `umbra render-node` replaces
  it.
- `apps/umbra` has tests at last, end to end, which run the executable:
  `tests/end_to_end/`.
- A render on one machine pays for a fork, a TCP connection and a copy of
  each film over the loopback. It no longer overlaps frames
  (docs/adr/0036-frames-render-one-after-another.md).
