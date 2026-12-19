# remote

The render node of a distributed render
(`docs/adr/0035-only-the-render-node-renders.md`,
`docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md`). The
module holds the render node's service of the coordinator node of
`include/umbra/coordinator/`, and the protocol between the two.

The module runs over a render node's one connection of `cluster`. It
depends on `core`, `cluster`, `device` and `render`. A render node joins
with the stage identity of `render`. The module holds no Hydra. The stage
a render node renders is a `NodeStage`, which the caller opens with the
render delegate (`apps/umbra/node_stage.h`). Neither `remote` nor the
render delegate depends on the other.

Public headers (`include/umbra/remote/`):

- `liveness.h`: how each end knows the other is still there.
  - `kHeartbeatInterval` and `kSilence`: how often each end sends a
    heartbeat, and the silence after which either end holds the other
    failed.
  - `Clock` and `SteadyClock`: what the heartbeats and the silence are
    timed with.
  - `SilenceWatch`: how long one end has heard nothing from the other.
  - `ProgressWatch`: how long a send has made no progress.
- `blocks.h`: the blocks of passes. The coordinator node cuts each block
  from a product's counter, sized to the render node's T
  (`docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md`).
  - `BlockFeed`: how a render node hands the passes of its blocks to its
    devices, and stops handing them out when the render node leaves.
  - `FeedBoard`: the passes each feed of a frame holds. It tells a device
    whose feed holds nothing whether another feed holds passes.
- `render_node.h`: the render node's service of the coordinator node.
  - `ServeRun`: serves one run. Given the run, the render node opens the
    stage itself and joins with the stage identity. It leaves, saying why,
    when it cannot open the stage or read a layer. It renders each frame
    announced on its devices, from one `BlockFeed` per product frame. It
    sends its partial films, a heartbeat every second, and its figures of
    each frame. It leaves the run cleanly on `kStop`, on its stop token,
    or when a device fails.
  - `NodeStage`: the stage the caller opens, which syncs, commits and
    finishes each frame.
  - `RenderNode` and `RunEnd`: how the render node introduces itself, and
    how its run ended.
  - **Level 2: a coordinator node and its render nodes** of
    `docs/architecture.md` gives what the render node exchanges with the
    coordinator node, message by message, and when a partial film is due.
- `render_node_figures.h`: `RenderNodeFigures`, what a render node measured
  of one frame. `kFigures` carries the figures to the coordinator node,
  which alone sums them up. The figures hold:
  - the load, with the first frame;
  - the sync, which ran while the frame before rendered;
  - the commit;
  - each device's fit and commit, its passes and render per product frame,
    and its time waiting for work;
  - the film wait, the peak RSS, the machine's state and the scene's file
    system.
- `protocol.h`: the messages of a render node's run, one connection per
  render node, and their layout.
  - The messages of joining: the run, the join with the stage identity,
    the refusal, and the leave.
  - The messages of a frame: the frames, each device's commit, the
    requests and blocks of passes, the grants of partial films, and the
    partial films.
  - A render node's heartbeat, and its figures of a frame.
  - `FilmSender`: sends a partial film a message at a time, header then
    chunks of its planes.

Private headers (`src/remote/`):

- `frame_feeds.h`: the feeds of the frames a render node renders, one per
  product frame. The feeds ask for passes and send the partial films.
- `frame_service.h`: the service of a run's frames, once the render node
  has joined. It receives the coordinator node's messages. It goes through
  the frames on a thread of its own, and runs the heartbeat.
- `outbox.h`: what a render node sends on its one connection. Partial
  films go out one at a time. Small messages posted meanwhile, such as
  block requests and heartbeats, go out between two chunks. The outbox
  sends everything on its own thread, so that no device waits on a send.
- `figures_wire.h`: how a render node's figures of a frame are laid out in
  a payload, for the two messages that carry them.
- `wire.h`: the little-endian writer and reader that build the payloads.
  They view large arrays in place instead of copying them.

The encoding does not depend on how a compiler lays out a struct. So a
coordinator node and its render nodes may be of different architectures,
amd64 and arm64. Every field is a number of fixed width, an enum, a string
or an array. Every struct crosses member by member. The planes of a
partial film cross where they lie, as their bytes.
