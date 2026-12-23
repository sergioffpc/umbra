# protocol

The `protocol` module is the protocol between a coordinator node and its
render nodes (`docs/adr/0035-only-the-render-node-renders.md`,
`docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md`). The
module holds the messages of a render node's run and their layout. It also
holds how each end knows the other is still there.

The messages cross a render node's one connection of `transport`. Both ends
use the module: the render node's `service`, and the coordinator node of
`run`. The module depends on these modules:

- `transport`, of `network`;
- `film`, `product`, `metric` and `provenance`, of `contract`;
- `core`, `quantity`, `identity`, `machine` and `math`, of `base`.

A render node joins with the stage identity of `provenance`. The module
holds no Hydra, and includes nothing of `render` or `device`.

Public headers (`include/umbra/network/protocol/`):

- `liveness.h`: how each end knows the other is still there.
  - `kHeartbeatInterval` and `kSilence`: how often each end sends a
    heartbeat, and the silence after which either end holds the other
    failed.
  - `Clock` and `SteadyClock`: what the heartbeats and the silence are
    timed with.
  - `SilenceWatch`: how long one end has heard nothing from the other.
  - `ProgressWatch`: how long a send has made no progress.
- `render_node_figures.h`: `RenderNodeFigures`, what a render node measured
  of one frame. `kFigures` carries the figures to the coordinator node,
  which alone sums them up. The figures hold:
  - the load, with the first frame;
  - the sync, which ran while the frame before rendered;
  - the commit;
  - each device's fit and commit, its held bytes by kind, its passes and
    render per product frame, and its time waiting for work;
  - the film wait, the peak RSS, the RSS as the devices committed and the
    part of it no figure counts, the machine's state and the scene's file
    system.
- `protocol.h`: the messages of a render node's run, one connection per
  render node, and their layout.
  - The messages of joining: the run, the render node ready with its stage
    identity (`kReady`), the acceptance or the refusal, and the leave
    (`kBye`).
  - The messages of a frame: the frames, each device's commit, the
    requests and blocks of passes, the grants of partial films, and the
    partial films. A render node also sends the passes a failed GPU lost
    (`kPassesLost`), for the coordinator node to hand out again.
  - A render node's heartbeat, and its figures of a frame. A render node
    beats from the run on. Its heartbeat carries the time its wait sampler
    caught on the disk and on the network mounts
    (`docs/adr/0077-a-hello-names-the-render-nodes-host.md`). Until it is
    ready, the heartbeat holds those times alone.
  - `FilmSender`: sends a partial film a message at a time, header then
    chunks of its planes.

Private headers (`src/network/protocol/`):

- `figures_wire.h`: how a render node's figures of a frame are laid out in
  a payload, for the two messages that carry them.
- `wire.h`: the little-endian writer and reader that build the payloads.
  They view large arrays in place instead of copying them.

The encoding does not depend on how a compiler lays out a struct. So a
coordinator node and its render nodes may be of different architectures,
amd64 and arm64. Every field is a number of fixed width, an enum, a string
or an array. Pass ranges cross sorted and apart, as `PassRanges` holds
them. Ranges that come out of order, overlap or touch fail the message. A frame's, a product's or a pass's index crosses as its
number, in 32 bits. Every struct crosses member by member. The planes of a
partial film cross where they lie, as their bytes. Every duration crosses
as its nanoseconds, a signed count of 64 bits
(`docs/adr/0057-the-protocol-has-no-version-of-its-own.md`). A message read
from the wire is written again as the same bytes. So the messages of
`protocol.h` hold each duration in whole nanoseconds. A render node's
figures hold durations of fractional seconds. Each of those crosses as a
count that reads back as the same duration (`wire.h`, `NanosecondsOf`).

The tests are in `tests/network/protocol/`.
