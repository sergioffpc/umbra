# service

How a render node serves its coordinator node. The coordinator node is the
process that directs a render, and a render node is a process that renders for
it, on the same machine or on another
([ADR 0035](../../../docs/adr/0035-only-the-render-node-renders.md),
[ADR 0037](../../../docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md)).
This module is the render node's side of their talk, and how an end of the
connection sends without waiting: through an outbox, a queue of messages with a
thread of its own. The render node sends through one, and the coordinator node
through one for each render node.

## A run, seen from the render node

1. The render node receives the run, and opens the scene itself. From here on,
   it sends a heartbeat every second, and judges the coordinator node's silence.
2. Its GPUs compile their programs, unless OptiX's cache holds them. Its
   heartbeats say since when, so the coordinator node shows the compile.
3. It says that it is ready, which scene it opened, and how long the compile
   took. The coordinator node accepts it, or refuses it when its own scene is
   another.
4. For each frame announced, it commits the frame on its devices. It asks for
   zones of image tiles, and the devices take smaller zones from them and
   render them. Meanwhile the host syncs the
   next frame.
5. Every film interval, it merges what the devices rendered into a partial film
   per product, and sends it once the coordinator node grants it. The film
   names how many passes it holds in each zone of the image that its devices
   rendered.
6. Once a frame is over, it sends its figures of the frame. Those of its first
   frame also carry its load of the stage and its compile.

A guided frame starts with a learning phase. Its devices take no pass until
the frame's field comes. The coordinator node's own render node first traces
the rounds that the coordinator node asks for, and sends their light samples,
and in a run with a display each camera's small image
(`include/umbra/contract/pass/learning.h`).
7. It leaves when the run ends, when it is asked to stop, or when it has a
   problem and cannot go on. Its products differ from those announced, for
   example, or a device fails in a way that halts the render. A GPU that fails as it renders sits
   out instead, while another device is left. The render node then says how
   many passes the GPU lost in each zone: the last ones that it held of those
   image tiles. A render node that is asked to stop before the
   coordinator node accepts it leaves without waiting for that. If its scene is
   opening, it leaves once the scene is open.

`docs/architecture.md` gives the exchange message by message, under **Level 2:
a coordinator node and its render nodes**.

## The module

The module runs over a render node's one connection of `transport`, and speaks
the messages of `protocol`. It depends on these modules:

- `transport` and `protocol`, of `network`;
- `film`, `pass`, `product`, `metric` and `provenance`, of `contract`;
- `core`, `quantity`, `identity`, `diagnostic`, `machine` and `thread`, of
  `base`.

It includes nothing of `render` or `device`, and links no OpenUSD library. The
caller opens the stage with the render delegate, and gives it as a `NodeStage`
(`apps/umbra/node_stage.h`). So neither `service` nor the render delegate
depends on the other.

Public headers (`include/umbra/network/service/`):

- `render_node.h`: the render node's service. This file owns what a render node
  is, how it joins and leaves a run, and when a partial film is due.
  - `ServeRun` serves one run, from the run received to its end.
  - `NodeStage` is the stage that the caller opens. It has its devices compile
    their programs, and syncs, commits and finishes each frame.
  - `RenderNode` is what the render node says of itself, and `RunEnd` how its
    run ended.
- `outbox.h`: `Outbox`, the queue of what one end of a connection sends, with a
  thread of its own that sends it. This file owns why no thread with other work
  waits for the network, why small messages go between the pieces of a film,
  and how a send that no longer moves ends its connection. `OutboxOptions`
  chooses what an outbox does: whether it sends films between what is posted,
  whether it is watched, and whether it sends or drops what is left as it
  goes. A watched outbox closes its connection once a send fails or no longer
  moves. A render node's outbox sends films, and each outbox of the
  coordinator node is watched (`src/coordinator/run/members.h`).

Private headers (`src/network/service/`):

- `frame_service.h`: `FrameService`, which receives the coordinator node's
  messages on one thread, and goes through the frames on another. `Beat` sends
  the heartbeats. They carry the time that the process waited on files, while
  the stage opens too
  ([ADR 0077](../../../docs/adr/0077-a-hello-names-the-render-nodes-host.md)).
- `frame_feeds.h`: `FrameFeeds`, the feeds of a frame, one per product. They
  ask for zones before the devices run out, and send the partial films. They
  also send back the passes that a failed GPU lost.
- `node_guidance.h`: `NodeGuidance`, the steps of a frame's learning phase, as
  the coordinator node gives them: a round to trace, the field to render with,
  or a stop. The devices wait on it, and send their samples and small images
  through it.
- `film_waits.h`: `FilmWaits`, how long the devices waited while a film went
  out. This file owns the film wait and the aside wait.

The tests are in `tests/network/service/`.
