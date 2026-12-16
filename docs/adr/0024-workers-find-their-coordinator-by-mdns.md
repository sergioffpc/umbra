# Workers find their coordinator by mDNS and come and go

Later decisions revise this one:

- docs/adr/0070-the-txt-record-says-the-build.md. The TXT record holds the
  coordinator's build, `version=<version>` and `commit=<commit>`, in place
  of `umbra=<version>`.
- docs/adr/0057-the-protocol-has-no-version-of-its-own.md. The TXT record
  holds no `proto`. A render node tries every coordinator of its cluster. A
  coordinator of another build refuses it at the handshake.
- docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md.
  Discovery stays open, but joining does not. A render node and a
  coordinator that hold a cluster token prove it to each other before any
  run crosses their connection.
- docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md. Render
  nodes take the workers' place. They connect over the loopback to a
  coordinator on their own machine. They join without a snapshot, once the
  coordinator has checked their stage's identity.

This decision extends docs/adr/0022-remote-devices-are-reached-over-tcp.md.
That ADR settles how a coordinator and its workers talk. This one adds what
that ADR leaves out:

- how a worker finds its coordinator;
- how a group of machines is named;
- what happens when a worker joins a render that has started, leaves it, or
  fails.

Everything ADR 0022 decides stands:

- two TCP connections per worker;
- blocks of sample passes from the coordinator's counter;
- the merge of the films and the denoise on the coordinator;
- a trusted network.

Distributed renders are batch renders, as every umbra render is. What
matters is the throughput of a run of frames, not the latency of an
interactive change.

Two more decisions revise this one:

- docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md. A run whose
  coordinator fails is resumed from its last checkpoint.
- docs/adr/0027-devices-run-one-frame-ahead.md. A late worker's snapshot is
  of the oldest frame in progress. The host copies live until every device
  has committed the frame. ADR 0027 is superseded by
  docs/adr/0036-frames-render-one-after-another.md, under which frames
  render one after another.

## A cluster has a name

A cluster is one coordinator and the workers that render for it, named by
a string. Several clusters can share a network. Both roles take the name on
the command line, and neither has a default. So a machine never joins a
cluster nobody chose for it.

- `umbra render scene.usd --cluster=<name>` renders as the coordinator of
  the cluster. Without `--cluster` it renders on its own devices only, as
  before.
- `umbra worker --cluster=<name> [--devices=cpu0,gpu0]` runs a worker of
  the cluster. Its `--devices` chooses among its own devices as
  docs/adr/0004-render-devices.md describes.

A cluster has at most one coordinator. A coordinator may find its name
already announced. It then refuses to start, with an error that names the
machine announcing it. It does not take another name. Two coordinators
under names that differ by a suffix would split the workers between them,
without anyone choosing it.

## The coordinator announces itself by mDNS

The coordinator announces its cluster with DNS-based service discovery
(RFC 6763) over multicast DNS (RFC 6762). It announces an instance
`<name>._umbra._tcp.local`:

- Its SRV record names the port of the coordinator's control connections.
- Its A records give the coordinator's IPv4 addresses.
- Its TXT record holds `proto=<version>`, the version of the protocol of
  ADR 0022. It also holds `umbra=<version>`, umbra's own version, for
  people to read.

Before the coordinator announces the name, it probes for it (RFC 6762,
section 8). A reply means the name is taken.

A worker asks for the instances of `_umbra._tcp` and listens to their
announcements. It takes the one whose instance name is its cluster's. It
ignores one whose `proto` differs from its own, with a warning on stderr
once per coordinator. The handshake of ADR 0022 checks the version again.
The worker opens both connections to the coordinator, control first. The
coordinator needs to know no worker in advance. A worker only needs to
reach the coordinator.

The tools of the platform see a cluster, because it is standard DNS-SD:
`avahi-browse -r _umbra._tcp` lists every coordinator on the network. umbra
speaks mDNS itself and needs no daemon. It does so through mjansson/mdns, a
C library of one header, behind a bridge in `src/ext/mdns`
(docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md). Its sockets
set `SO_REUSEPORT`, so umbra and an `avahi-daemon` share port 5353 on the
same machine.

mDNS runs on every interface that has multicast, except loopback. The
coordinator listens on every address. `--interface=<name>`, in both roles,
limits the announcement, the discovery and the listening socket to one
interface. It serves a machine on both a render network and an office
network. Only IPv4 is covered. IPv6 is left to a later decision. Multicast
does not cross Docker's bridge network. So a container of umbra in a
cluster runs with `--network host`.

## Workers are long-lived

A coordinator lives as long as its run of frames. A worker lives until it
is stopped. When its coordinator ends, the coordinator closes its
connections and withdraws its announcement with a TTL of 0. The worker
then frees its render data and goes back to discovery, to serve the next
coordinator of its cluster. A render farm starts its workers once, as
services, and every render after uses them.

The coordinator starts rendering on its own devices as soon as it starts.
It does not wait for workers, which join as they find it. Its first commit
waits only for the workers whose connections are open and whose join is
not yet read. It waits for each for at most 5 seconds. So such a worker
renders the run from its first frame.

With `--devices=none` the coordinator renders on no device of its own. A
frame then waits, with a message on stderr, until at least one worker
renders it. Only a worker or an interrupt ends the wait.

## A worker joins at any time

Every worker receives a session id from the coordinator when it connects,
counting up from 1. The coordinator's own devices are 0.

A worker that connects while a run renders receives a snapshot over its
data connection. The snapshot is the change set of the whole stage as of
the oldest frame in progress, with every prim added. The committer's
ledger holds only ids. The host copies are freed once every device has
committed the frame. So the snapshot is built from the coordinator's own
copy of the stage. The device that stands for the workers keeps that copy,
from the change sets it commits, as every device keeps its render data.

The cost is memory. Beside the host copies of a commit, a cluster
coordinator holds the stage once more, in host memory, for the whole run.
The copy evolves in two steps:

1. At first the copy is the first change set. That change set adds every
   prim to devices that hold nothing, so it is itself the snapshot of its
   frame. The copy keeps the bytes the coordinator sends, shared with the
   sends. A late worker is sent those bytes.
2. A later change set may apply to the copy, or a worker may go back a
   frame. The copy then reads those bytes into prims of its own, which hold
   the stage in their place. For as long as that takes, the change set is
   held twice. It is also held twice while its bytes still go out after it
   is read.

The change sets of later commits follow the snapshot, in order, on the same
connection, as for every worker. The worker builds its render data from
them. It then asks for blocks of passes of the product that is rendering.
If this product has none left to hand out, it asks for blocks of the next
product.

Pass s is the same computation on every device
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). So a
worker that joins late changes which machine renders a pass, not what the
pass computes. The coordinator merges the films of a product in the order
of their session ids. With the same workers, a product is the same to the
bit from run to run. With other workers, it differs only in the rounding of
the weighted merge.

## A worker leaves cleanly, or fails

On SIGINT or SIGTERM a worker leaves cleanly:

1. It asks for no more blocks. Its devices take no more batches from its
   own counter. Each device finishes the batch it holds. So the passes the
   worker has rendered of its current block are a prefix of that block.
2. It merges its devices' films and sends one film and one count, as at the
   end of a product. The coordinator merges them.
3. Over its control connection, it says it leaves. It names the passes it
   took and the rest of its blocks. The coordinator returns those to the
   counter.
4. It reads its control connection and drops what comes. It does so until
   the coordinator answers with the end of the run, or the connection
   closes, however long that takes. Only then does it close its
   connections.

The coordinator answers once it has read the film of step 2. The reason is
a reset. A connection closed with bytes unread on the worker's end, such as
a change set on its way, is reset. A reset drops what the coordinator has
not read yet. So the answer comes only once nothing the coordinator needs
is left to drop.

A second interrupt while the worker leaves ends the worker at once, as a
failure. This includes the wait for the answer.

The coordinator keeps a list of returned ranges of passes beside the
counter of ADR 0021. The counter stays a lock-free atomic. A worker that
asks for a block takes a returned range first. It takes new passes from
the counter once the list is empty. No pass is lost, and none is rendered
twice into the merge.

A worker fails when it stops without leaving: it crashes, its machine
stops, or its network does. The coordinator detects a failure in these
ways:

- The worker sends a heartbeat on its control connection every second. Any
  message counts as one. The coordinator holds a worker failed after five
  seconds with no message.
- The coordinator holds a worker failed when either of its connections
  fails or closes before it leaves. TCP keepalive catches a peer that
  vanished with its connections open.
- A worker's heartbeat may run while nothing reads its data connection.
  Such a worker is never silent. So the coordinator also holds it failed
  once a send to it makes no progress for those five seconds. No progress
  means no byte written to its data connection. Progress counts, not
  completion. So a change set of gigabytes on a slow link that keeps moving
  fails no one.

A commit may wait for its change set to go out to such a worker. That
commit then goes on without the worker, and what was still queued for it is
dropped.

A failed worker has sent no film for the product it was rendering. So
every block it took of that product returns to the list of returned
ranges, for the other devices to render. What it sent for earlier products
stays merged.

The coordinator therefore holds the passes of a block it hands out until it
has taken in a film that holds them. Holding them until the worker reports
them taken is not enough. A worker may fail after its last request, with
its film still on its way. Its passes are then rendered again, at any
moment of the product. A product ends only once every film of it is in.

The coordinator drops whatever else arrives from a failed worker. A worker
that comes back joins as a new one, with a snapshot and a new session id.

These times are constants of umbra's, not options. A batch render loses
little to a few seconds of detection, against frames of minutes. A shorter
timeout would hold failed a worker that is only busy. Such a worker may be
building its render data from a change set of gigabytes. The heartbeat runs
on a thread of its own, which that work does not block.

## A failed coordinator ends the run

The coordinator is the one machine a run cannot lose. It sends the same
heartbeat to each worker. A worker may hear nothing for five seconds. Its
connections may close before the coordinator ends the run. In either case
the worker drops what it is rendering, frees its render data and goes back
to discovery. The run fails. The operator resumes it from its last
checkpoint (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).

A cache may hold a failed coordinator's announcement until its TTL runs
out. A worker that cannot connect to it tries again after 1, 2, 4 and up to
30 seconds, while it listens for new announcements. A new coordinator takes
the name at once, since a failed one does not answer its probe.

## Testing

Unit tests run the logic most likely to break over a transport in memory,
with no network. That logic is joining, leaving, failing and returning
ranges of passes. In the tests a worker leaves or fails in the middle of a
product, and another joins during the run. Every pass must reach the merge
exactly once.

Discovery has two halves: the coordinator's claim of its name, and the
worker's search for it. Both are state machines, tested by playing the
link. The tests build and read their messages with the bridge's encoders
of PTR, SRV and TXT records. The tests step the time and open no socket.
The handshake runs over TCP on the loopback.

The tests cover `src/` alone. So no test runs a coordinator and its workers
as processes of umbra. The macro benchmarks do. They render a scene on a
cluster of workers on one machine, each on a CPU set of its own. The
workers run in a network namespace of their own with a veth pair, which has
the multicast that loopback lacks.

## Considered options

- **A multicast beacon of umbra's own**, a datagram with the cluster's name
  and port, sent every second. It needs neither a library nor a daemon. But
  no tool of the platform sees it. It reinvents what DNS-SD already
  standardizes: probing for a name, withdrawing it, caching it with a TTL.
- **Avahi.** Its library is LGPL-2.1, off the license allow-list. It needs
  `avahi-daemon` and D-Bus on every machine, inside the container too.
- **mDNSResponder**, Apple's, under Apache-2.0, through its embedded POSIX
  responder. It is a large code base made for macOS, for the small part of
  DNS-SD that umbra uses.
- **mDNS of umbra's own.** It keeps the license allow-list as it was. The
  cost is a DNS encoder and parser to maintain. The Unlicense of
  mjansson/mdns is permissive and asks nothing of umbra. So mjansson/mdns
  joins the allow-list instead.
- **A default cluster name.** A worker started without one would join
  whatever coordinator used the default, possibly someone else's.
- **Renaming a coordinator whose name is taken**, as DNS-SD does by
  default. It would split the workers of one cluster between two
  coordinators.
- **The coordinator connecting to its workers.** It would need to know them
  before the run, and to reach every one of them.
- **Electing a new coordinator when one fails.** It needs the
  coordinator's state replicated on the workers: the stage, the counter and
  the films. A batch render recovers from such a failure by resuming the
  run from its checkpoint.
- **Waiting for a number of workers before the first frame.** The
  coordinator's devices would wait idle. A worker that joins late still
  takes its share of the passes.

## Consequences

- umbra gains a dependency, mjansson/mdns, under the Unlicense. It joins
  the license allow-list of `CONTRIBUTING.md` and of the CI check of the
  versions manifest.
- umbra gains a command, `umbra worker`, and the options `--cluster` and
  `--interface`. `--devices` accepts `none` on the coordinator.
- The device that stands for the workers keeps a copy of the stage in the
  coordinator's host memory. It is the stage held once more, beside the
  host copies. The copy is first the first change set's bytes, the bytes it
  sends, until a later change set applies. It is then prims read from those
  bytes. The device takes from the copy a snapshot of the whole stage for
  every worker that joins after the first commit. A large stage makes a
  late worker wait before it renders.
- The coordinator holds returned ranges beside the atomic counter of ADR
  0021. It tracks which blocks each worker holds of the current product,
  until their passes are in a film taken in.
- A worker that fails costs its share of the current product, which the
  others render again. A coordinator that fails costs what the run rendered
  since its last checkpoint.
- A cluster in containers runs on the host's network.
- Nothing in discovery is authenticated, as nothing in ADR 0022 is. Any
  machine on the network can announce a cluster's name first, or join it.
