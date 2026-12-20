# service

The `service` module is the render node's service of the coordinator node
of a distributed render (`docs/adr/0035-only-the-render-node-renders.md`,
`docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md`). The
render node serves one run: it joins, renders each frame announced, and
sends its partial films and its figures.

The module runs over a render node's one connection of `transport`. It
speaks the messages of `protocol`. It depends on these modules:

- `transport` and `protocol`, of `network`;
- `film`, `pass`, `product`, `metric` and `provenance`, of `contract`;
- `core`, `quantity`, `identity`, `diagnostic`, `machine` and `thread`, of
  `base`.

A render node joins with the stage identity of `provenance`. The module
holds no Hydra, and includes nothing of `render` or `device`. The stage a
render node renders is a `NodeStage`, which the caller opens with the
render delegate (`apps/umbra/node_stage.h`). Neither `service` nor the
render delegate depends on the other.

Public headers (`include/umbra/network/service/`):

- `render_node.h`: the render node's service of the coordinator node.
  - `ServeRun`: serves one run. Given the run, the render node starts its
    heartbeat, opens the stage itself, and says it is ready (`kReady`)
    with the stage identity. It leaves, saying why,
    when it cannot open the stage or read a layer. It renders each frame
    announced on its devices, from one `BlockFeed` per product frame
    (`include/umbra/contract/pass/blocks.h`). It sends its partial films, a
    heartbeat every second from the run on, and its figures of each frame.
    The heartbeat carries the process's sampled waits on FUSE mounts, while
    the stage opens too
    (`docs/adr/0077-a-hello-names-the-render-nodes-host.md`). It leaves the
    run cleanly on `kStop`, on its stop token, or when a device fails and
    halts its render. A GPU that fails as it renders sits out instead, and
    the render node sends back the passes it lost (`kPassesLost`).
  - `NodeStage`: the stage the caller opens, which syncs, commits and
    finishes each frame.
  - `RenderNode` and `RunEnd`: how the render node introduces itself, and
    how its run ended.
  - `docs/architecture.md` gives the exchange message by message, under
    **Level 2: a coordinator node and its render nodes**. It also says when
    a partial film is due.

Private headers (`src/network/service/`):

- `film_waits.h`: how a render node counts its devices' waits against its
  partial films' sends. A wait with no pass at hand counts into the film
  wait. A wait after a device stepped aside counts into the aside wait.
- `frame_feeds.h`: the feeds of the frames a render node renders, one per
  product frame. The feeds ask for passes and send the partial films. They
  take back the passes a failed GPU lost, and send them to the coordinator
  node.
- `frame_service.h`: the service of a run's frames, once the render node
  has joined. It receives the coordinator node's messages. It goes through
  the frames on a thread of its own. It also holds the heartbeat, which
  beats from the run on.
- `outbox.h`: what a render node sends on its one connection. Partial
  films go out one at a time. Small messages posted meanwhile, such as
  block requests and heartbeats, go out between two chunks. The outbox
  sends everything on its own thread, so that no device waits on a send.

The tests are in `tests/network/service/`.
