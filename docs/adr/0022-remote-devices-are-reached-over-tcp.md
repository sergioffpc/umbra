# Devices of other machines are reached over TCP

Later decisions revise or extend this one:

- Revised by docs/adr/0057-the-protocol-has-no-version-of-its-own.md. The
  protocol has no version. Both ends refuse a peer of another build of umbra
  when their connection opens.
- Revised by
  docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md. A
  coordinator and a render node that hold a cluster token prove it to each
  other when their connection opens. Confidentiality stays the network's.
- Revised by
  docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md. Render
  nodes, local or remote, are reached over one TCP connection, which no
  scene crosses. `umbra render` forks a render node of its own.
- Revised by docs/adr/0031-a-cluster-runs-one-build-of-umbra.md. It says
  which coordinator and worker pair, and what the protocol's version means.
- Extended by docs/adr/0024-workers-find-their-coordinator-by-mdns.md. It
  says how a worker finds its coordinator, joins a render that has started,
  leaves it, or fails.
- Revised by docs/adr/0027-devices-run-one-frame-ahead.md. A worker's
  devices commit each frame as they move to it. They render the products of
  up to two frames at once. ADR 0027 is superseded by
  docs/adr/0036-frames-render-one-after-another.md, under which no device
  ever holds two frames.

This decision settles how a render reaches devices on other machines.
docs/adr/0004-render-devices.md and
docs/adr/0013-devices-render-from-their-own-memory.md leave that to one
machine. It extends
docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md on how
devices take sample passes when some of them are remote.

A distributed render has one coordinator and any number of workers. The
coordinator is the machine that runs Hydra, the render pass and the render
buffers. A worker is a machine whose devices join the render. Each worker
runs umbra as a process of its own. Its devices render from their own
memory, as every device does (ADR 0013). A worker receives the change set
of each commit and builds its own render data from it. Nothing crosses the
network in the hot path.

## Two TCP connections per worker

The coordinator holds two TCP connections to each worker:

- **The control connection** carries small messages that must not wait
  behind large ones. These are the frame parameters, the blocks of sample
  passes, the progress, the end of a product and errors. It sets
  `TCP_NODELAY`, so a message leaves as soon as it is written.
- **The data connection** carries the large transfers. The coordinator sends
  the worker the change set of each commit, with its compiled shaders and
  texels. The worker sends back the films with their counts of passes. Its
  socket buffers are sized for the bandwidth of the link times its round
  trip, so a transfer fills the link.

Separating them keeps a block of passes from waiting behind a change set of
gigabytes. Every message on either connection is framed by its length and
its kind, in little-endian byte order. Both ends refuse a peer of another
protocol version when the connections open.

## Blocks of passes

The counter of ADR 0021 stays on the coordinator. A `fetch_add` across the
network costs tens of microseconds, where one on the machine costs tens of
nanoseconds. So a worker does not take a batch from it per device. Instead:

1. The worker takes a block of passes over its control connection. The
   block is large enough to keep all its devices busy for at least a few
   hundred milliseconds.
2. The worker's devices take their batches from a counter of the worker's
   own over that block, as they would on one machine.
3. The worker asks for its next block before the current one runs out, so
   its devices do not wait for the round trip.

A worker that renders faster takes more blocks.

When the counter is exhausted, each worker merges its devices' films as
ADR 0021 merges them. It sends one film and one count over its data
connection. The coordinator merges the workers' films with its own
devices' films, weighted by their counts, in a fixed order of the workers.

A periodic checkpoint
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md) asks the devices for
copies of their films while they render:

1. The coordinator asks each worker that renders a product for its film so
   far, in a small message on the control connection.
2. The worker's devices copy their films between two batches. A device that
   has not done so within a second answers with its last copy.
3. The worker sends their merge, with the ranges of the passes it holds, on
   the data connection. Its devices render on meanwhile.
4. The coordinator merges those films into the checkpoint, as it merges its
   own devices' copies.

The coordinator does not pass a display's requests, every few hundred
milliseconds, on to the workers. A checkpoint's requests come once per
interval.

The denoiser runs on the coordinator, once per product, as it does on one
machine. It runs on the render buffers that this final merge fills. No
worker denoises its own film, for three reasons:

- A worker's film holds only part of the samples. So it is noisier, and
  its denoise smooths away more detail.
- The denoiser is not linear. So a mean of denoised films is not the
  denoise of their mean.
- Each denoised pixel depends on a wide neighborhood. So the denoiser needs
  the whole converged image.

## A trusted network

The connections carry no encryption and no authentication of their own. A
distributed render runs on a network its machines trust, such as a render
farm's. Across a network that is not trusted, the connections go through a
tunnel that the operator provides, such as WireGuard or SSH.

## RDMA, later

On a cluster with InfiniBand or RoCE, RDMA could replace the data
connection, through UCX or libfabric. Films and change sets would then move
between memories without a copy by either CPU. That is left to a later
decision, once measurements show the data connection limits a render. The
control connection would stay on TCP.

## Considered options

- **UDP.** Every message must arrive, whole and in order. A lost block of
  passes leaves samples unrendered. A lost part of a change set leaves a
  worker's render data wrong. umbra would reimplement retransmission,
  ordering and congestion control on top of UDP.
- **QUIC.** Its streams avoid the head-of-line blocking of one TCP
  connection, and it brings TLS 1.3. On a render farm's network packets are
  rarely lost, so head-of-line blocking rarely occurs. Two connections avoid
  it between the control and the data. QUIC runs in user space. So it costs
  more CPU per byte than TCP and lowers the throughput of large transfers,
  on CPUs that are rendering. It also needs a library and certificates,
  inside a network that is trusted.
- **gRPC.** It brings HTTP/2 and Protocol Buffers, which serialize the
  change set once more and copy it again. It brings a dependency of its own,
  for messages umbra defines anyway.
- **MPI.** It fits clusters. But it needs its launcher and its runtime on
  every machine, and a failed rank ends the whole job. Workers that join a
  render as umbra's own processes need neither.
- **One TCP connection per worker.** A block of passes would wait behind a
  change set or a film, and the worker's devices would stall.
- **One shared counter that every remote device takes batches from.** Each
  batch would wait for a round trip across the network.
- **Each worker denoising its film before sending it.** It would spread the
  denoiser's work across the machines. But it would denoise noisier images
  and merge their errors, which a mean does not cancel.

## Consequences

- A worker holds a replica of the scene in each of its devices, as every
  machine does. The change set crosses the network once per worker and per
  commit. The worker then copies it once per device.
- The first commit of a render sends the whole scene to every worker. So a
  large scene starts later on a distributed render than on one machine.
- How evenly the machines finish depends on the size of a block. A larger
  block costs fewer round trips. It also leaves a slower machine more work
  to finish once the counter is exhausted.
- With a display, the coordinator shows two kinds of film. One kind is the
  copies its own devices make when it asks. The other is the films workers
  send as they render. How often a worker sends one is a constant of
  umbra's, so a display costs bandwidth on the data connection. The
  workers' films for a display are decided and not built. A worker sends its
  film once it is done with a product. The display shows the workers'
  passes once every worker's film is in, or as a periodic checkpoint's copy
  holds them.
- A periodic checkpoint costs one film per worker and per product rendering
  on each data connection, once per checkpoint interval.
- Nothing in the protocol is encrypted. Its security is the network's.
