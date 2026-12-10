# remote

A distributed render's render node
(`docs/adr/0035-only-the-render-node-renders.md`,
`docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md`): its
service of the coordinator of `include/umbra/coordinator/`, and the
protocol between them. It runs over a render node's one connection of
`cluster`, and
depends on `core`, `cluster`, `device`, and `render`, whose stage identity
a render node joins with. It holds no Hydra: the stage it renders is the
`NodeStage` its caller opens with the render delegate
(`apps/umbra/node_stage.h`), and neither module depends on the other.

Public headers (`include/umbra/remote/`):

- `liveness.h`: the heartbeats and the silence after which either end
  holds the other failed, the clock that times them, `SilenceWatch`, and
  `ProgressWatch`, which times a send that makes no progress.
- `blocks.h`: the blocks of passes, which the coordinator cuts from the
  product's counter, each sized to the render node's T
  (`docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md`), and
  `BlockFeed`, how a render node hands their passes to its devices, and how
  it stops handing them out when the render node leaves.
- `render_node.h`: `ServeRun`, the render node's service of the coordinator
  of `include/umbra/coordinator/` (`docs/adr/0035-only-the-render-node-renders.md`):
  given the run, it opens the
  stage itself through the `NodeStage` its caller opens with the render
  delegate, joins with the identity of the stage it opened, or leaves,
  saying why, when it cannot open it or read a layer, and renders each
  frame announced, from the frame in progress when it joins mid-run, synced on the host
  while the frame before rendered and committed on its devices once
  announced (`docs/adr/0036-frames-render-one-after-another.md`), its
  products checked against the announcement and its products' passes from
  one `BlockFeed` per product frame, asking for passes while it holds
  fewer than its devices that fit the frame; it sends a partial film of each product frame
  every T, the film interval of the last block it received, which its
  devices make by swap and zero, and the last at once
  as they leave the product frame, each once the coordinator lets it
  (`kFilmReady`, then `kFilmSend`), from the merged planes where they lie;
  and every second a heartbeat with the passes its devices have finished
  of each product frame of the current frame, which its feeds count as
  each batch renders. A frame announced while its devices are still on
  the one before, as for a render node that joined at its end, ends that
  one's feeds, so that its devices leave it. A device that waits for
  passes hands its film over first, and that film goes at once. It leaves
  the run cleanly on `kStop`, on its stop token, or when a device fails:
  its feeds hand out nothing more, the films of what its devices rendered
  go, then `kLeave`, with the reason and the error, and it waits for the
  coordinator to close the connection. Once a frame is over, as the next
  is announced or the run ends, it sends its figures of it (`kFigures`):
  the stage's, each device's time waiting for work, the time its devices
  waited while a film went out, its peak RSS and its machine's state; a
  clean leave carries them. After `kEnd` it waits for the coordinator to
  close the connection.
- `render_node_figures.h`: `RenderNodeFigures`, what a render node
  measured of one frame, as `kFigures` carries it to the coordinator,
  which alone sums it up: the load with its first frame, the sync, which
  ran while the frame before rendered, the commit, each device's fit,
  commit, passes and render per product frame and time waiting for work,
  the film wait, its peak RSS, its machine's state and the scene's file
  system.
- `protocol.h`: the messages of a render node's run, one connection per
  render node, and their layout: the run, the join with the stage's
  identity, the refusal, the frames, each
  device's commit, the leave, the requests and blocks of passes, the
  films' authorization, a render node's heartbeat, its figures of a frame,
  and the partial films, header then chunks of their planes, which `FilmSender`
  sends a message at a time.

Private headers (`src/remote/`): `frame_feeds.h`, the feeds of the frames
a render node renders, one per product frame, which ask for passes and
send the partial films; `frame_service.h`, the service of a run's frames
once the render node has joined, which receives the coordinator's
messages and goes through the frames on a thread of its own, and the
heartbeat; `outbox.h`, what a render node sends on
its one connection, a film at a time, the small messages posted meanwhile
(block requests, heartbeats) sent between two of its chunks, all of them on
the outbox's own thread, so that no device waits on a send;
`figures_wire.h`, how a render node's figures of a frame are laid out in
a payload, for the two messages that carry them; `wire.h`, the
little-endian writer and reader the payloads are built with, which views
large arrays in place instead of copying them.

The encoding does not depend on how a compiler lays out a struct, so a
coordinator and its render nodes may be of different architectures, amd64
and arm64: the writer and the reader take numbers of fixed width and enums
only, and every struct crosses member by member. The planes of a partial
film cross where they lie, as their bytes.
