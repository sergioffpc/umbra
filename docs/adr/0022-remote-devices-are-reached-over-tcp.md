# Devices of other machines are reached over TCP

Revised by docs/adr/0057-the-protocol-has-no-version-of-its-own.md:
the protocol has no version, and both ends refuse a peer of another build
of umbra when their connection opens.
Revised by
docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md: a
coordinator and a render node that hold a cluster token prove it to each
other when their connection opens; confidentiality stays the network's.
Revised by docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md:
render nodes, local or remote, are reached over one TCP connection, which
no scene crosses, and `umbra render` forks a render node of its own.
Revised by docs/adr/0031-a-cluster-runs-one-build-of-umbra.md, on which
coordinator and worker pair and on what the protocol's version means.
Extended by docs/adr/0024-workers-find-their-coordinator-by-mdns.md, on how
a worker finds its coordinator, joins a render that has started, leaves
it, or fails. Revised by docs/adr/0027-devices-run-one-frame-ahead.md: a
worker's devices commit each frame as they move to it, and render the
products of up to two frames at once. ADR 0027 is superseded by
docs/adr/0036-frames-render-one-after-another.md, under which no device
ever holds two frames.

This decision settles how a render reaches devices on other machines, which
docs/adr/0004-render-devices.md and
docs/adr/0013-devices-render-from-their-own-memory.md leave to one machine.
It extends docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md
on how devices take sample passes when some of them are remote.

A distributed render has one coordinator, the machine that runs Hydra, the
render pass and the render buffers, and any number of workers, machines
whose devices join the render. Each worker runs umbra as a process of its
own. Its devices render from their own memory, as every device does
(ADR 0013): a worker receives the change set of each commit and builds its
own render data from it, and nothing crosses the network in the hot path.

## Two TCP connections per worker

The coordinator holds two TCP connections to each worker:

- **The control connection** carries small messages that must not wait
  behind large ones: the frame parameters, the blocks of sample passes, the
  progress, the end of a product and errors. It sets `TCP_NODELAY`, so a
  message leaves as soon as it is written.
- **The data connection** carries the large transfers: the change set of
  each commit, with its compiled shaders and texels, from the coordinator
  to the worker, and the films with their counts of passes from the worker
  back to the coordinator. Its socket buffers are sized for the bandwidth
  of the link times its round trip, so a transfer fills the link.

Separating them keeps a block of passes from waiting behind a change set of
gigabytes. Every message on either connection is framed by its length and
its kind, in little-endian byte order, and both ends refuse a peer of
another protocol version when the connections open.

## Blocks of passes

The counter of ADR 0021 stays on the coordinator. A `fetch_add` across the
network costs tens of microseconds, where one on the machine costs tens of
nanoseconds, so a worker does not take a batch from it per device. It takes
a block of passes over its control connection, large enough to keep all its
devices busy for at least a few hundred milliseconds, and its devices take
their batches from a counter of the worker's own over that block, as they
would on one machine. The worker asks for its next block before the current
one runs out, so its devices do not wait for the round trip. A worker that
renders faster takes more blocks.

When the counter is exhausted, each worker merges its devices' films as
ADR 0021 merges them, and sends one film and one count over its data
connection. The coordinator merges the workers' films with its own devices',
weighted by their counts, in a fixed order of the workers.

A periodic checkpoint
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md) asks the devices for
copies of their films while they render. The coordinator asks each worker
that renders a product for its film so far, a small message on the control
connection. The worker's devices copy their films between two batches, a
device that has not within a second answering with its last copy, and
the worker sends their merge, with the ranges of the passes it holds, on
the data connection, while its devices render on. The coordinator merges
those films into the checkpoint as it merges its own devices' copies. A
display's requests, every few hundred milliseconds, are not passed on to
the workers: a checkpoint's come once per interval.

The denoiser runs on the coordinator, once per product, on the render
buffers this final merge fills, as it does on one machine. No worker
denoises its own film. A worker's film holds only part of the samples, so
it is noisier and its denoise smooths away more detail. The denoiser is not
linear, so a mean of denoised films is not the denoise of their mean. And
each denoised pixel depends on a wide neighborhood, so the denoiser needs
the whole converged image.

## A trusted network

The connections carry no encryption and no authentication of their own: a
distributed render runs on a network its machines trust, such as a render
farm's. Across a network that is not trusted, the connections go through a
tunnel that the operator provides, such as WireGuard or SSH.

## RDMA, later

On a cluster with InfiniBand or RoCE, the data connection could be replaced
by RDMA, through UCX or libfabric, so that films and change sets move
between memories without a copy by either CPU. That is left to a later
decision, once measurements show the data connection limits a render. The
control connection would stay on TCP.

## Considered options

- **UDP.** Every message must arrive, whole and in order: a lost block of
  passes leaves samples unrendered, and a lost part of a change set leaves
  a worker's render data wrong. umbra would reimplement retransmission,
  ordering and congestion control on top of it.
- **QUIC.** Its streams avoid the head-of-line blocking of one TCP
  connection, and it brings TLS 1.3. On a render farm's network packets are
  rarely lost, so head-of-line blocking rarely occurs, and two connections
  avoid it between the control and the data. QUIC runs in user space, so it
  costs more CPU per byte than TCP and lowers the throughput of large
  transfers, on CPUs that are rendering. It also needs a library and
  certificates, inside a network that is trusted.
- **gRPC.** It brings HTTP/2 and Protocol Buffers, which serialize the
  change set once more and copy it again, and a dependency of its own, for
  messages umbra defines anyway.
- **MPI.** It fits clusters, but it needs its launcher and its runtime on
  every machine, and a failed rank ends the whole job. Workers that join a
  render as processes of umbra's need neither.
- **One TCP connection per worker.** A block of passes would wait behind a
  change set or a film, and the worker's devices would stall.
- **One shared counter that every remote device takes batches from.** Each
  batch would wait for a round trip across the network.
- **Each worker denoising its film before sending it.** It would spread the
  denoiser's work across the machines, but would denoise noisier images and
  merge their errors, which a mean does not cancel.

## Consequences

- A worker holds a replica of the scene in each of its devices, as every
  machine does: the change set crosses the network once per worker and per
  commit, then is copied once per device on the worker.
- The first commit of a render sends the whole scene to every worker, so a
  large scene starts later on a distributed render than on one machine.
- How evenly the machines finish depends on the size of a block: a larger
  block costs fewer round trips, and leaves a slower machine more work to
  finish once the counter is exhausted.
- With a display, the coordinator shows the copies its own devices make
  when it asks, and the films workers send as they render. How often a
  worker sends one is a constant of umbra's, so a display costs bandwidth on
  the data connection. The workers' films for a display are decided and not
  built: a worker sends its film once it is done with a product, and the
  display shows the workers' passes once every worker's film is in, or as
  a periodic checkpoint's copy holds them.
- A periodic checkpoint costs one film per worker and per product
  rendering on each data connection, once per checkpoint interval.
- Nothing in the protocol is encrypted; its security is the network's.
