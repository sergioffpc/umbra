# remote

A distributed render's two ends
(`docs/adr/0022-remote-devices-are-reached-over-tcp.md`,
`docs/adr/0024-workers-find-their-coordinator-by-mdns.md`): the coordinator's
workers, which its render drives as one device, and the worker's service of
its coordinator. It runs over the connections of `cluster`, and depends on
`core`, `cluster`, `device`, and `render`, whose stage identity a render
node joins with.

Public headers (`include/umbra/remote/`):

- `workers.h`: the run of a distributed render, and `Workers`, the
  coordinator's workers as the last device of its render, one that renders
  several products at once. It accepts the workers that connect, sends each
  frame's change set to those that render the run as soon as it is built,
  hands them blocks of each product's passes, takes back as returned ranges
  the passes a worker that leaves did not render, and merges their films,
  with the ranges of the blocks they rendered. Each worker moves to the
  next product, of its frame or the next, once it finds no pass left of
  its own, while the others finish theirs. A counter stopped, as the run
  suspends or is cancelled, hands out no more blocks: each worker finishes
  those it holds and sends its film. Those present at the run's first
  commit render it; without devices of its own, the coordinator waits
  there for one until the render is halted (`Halt`), as the run stops.
  Without devices of its own, it also sends a worker back to passes returned to a frame
  every other one has left, rebuilding its render data from the snapshot
  of that frame first when its devices have moved on. One that joins later catches up from a snapshot of
  the stage of the oldest frame in progress, then renders a product with a
  pass at hand. A worker silent for 5 s, from its join on, or whose
  connection closes before it leaves, is lost: every pass of its blocks not
  in a film taken in goes back, and the render goes on without it. What
  goes out on a worker's data connection goes from a queue of its own, so
  that one that stops reading holds up only itself; once no byte of a send
  to it has left for 5 s, it is lost too, as a silent one, and its queue
  dropped. It answers a checkpoint's copy request, never a display's, by
  asking each worker on the product for its film so far, and merges the
  films it has and the copies the workers send, with the ranges of passes
  each holds, into its own; a worker that sends nothing towards its answer
  for 5 s is lost.
- `liveness.h`: the heartbeats and the silence after which either end
  holds the other failed, the clock that times them, `SilenceWatch`, and
  `ProgressWatch`, which times a send that makes no progress.
- `worker.h`: `Serve`, a worker's service of one coordinator: it keeps
  each change set until its devices move to that frame, then they commit
  it and render each product of the frame from the blocks it asks for, and
  it sends one merged film per product. Asked to stop, it leaves the run
  cleanly: its devices finish their batches, it sends the film of what
  they rendered, then the rest of its blocks. Asked for its film while a
  product renders, it has its devices copy theirs between two batches and
  sends their merge, with the ranges of passes it holds, as its devices
  render on. A coordinator silent for
  5 s, or whose connections close, is lost, and the service ends.
- `blocks.h`: the blocks of passes, which the coordinator cuts from the
  product's counter, and `BlockFeed`, how a worker hands their passes to
  its devices and asks for the next block, sized for about half a second
  of work, before they run out, and how it stops handing them out when the
  worker leaves.
- `returned_passes.h`: `ReturnedPasses`, where the coordinator keeps the
  returned ranges of a product it renders and the passes held, those of
  its workers' blocks until a film holding them is taken in, beside the
  product's counter, which keeps it for as long as the product lasts,
  under a lock of its own. Its workers' blocks take a returned range
  before new passes, and the coordinator's devices take from it once the
  counter has no new pass, coming back for what returns once they have
  left, so every pass is merged exactly once. A lost worker's passes in no film taken in
  come back to it as a leave's do.
- `films.h`: `MergeInSessionOrder`, how the coordinator merges the workers'
  films in the order of their session ids, whatever order they arrived in.
- `render_node.h`: `ServeRun`, the render node's service of the coordinator
  of `include/umbra/coordinator/` (`docs/adr/0035-only-the-render-node-renders.md`),
  beside the workers' path it is to replace: given the run, it opens the
  stage itself through the `NodeStage` its caller opens with the render
  delegate, joins with the identity of the stage it opened, or leaves,
  saying why, when it cannot open it or read a layer, and renders each
  frame announced, from the frame in progress when it joins mid-run, synced on the host
  while the frame before rendered and committed on its devices once
  announced (`docs/adr/0036-frames-render-one-after-another.md`), its
  products checked against the announcement and its products' passes from
  one `BlockFeed` per product frame, asking for passes while it holds
  fewer than its devices that fit the frame; it sends a partial film of each product frame
  every T, which its devices make by swap and zero, and the last at once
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

Private headers (`src/remote/`): `outbox.h`, what a render node sends on
its one connection, a film at a time, the small messages posted meanwhile
(block requests, heartbeats) sent between two of its chunks; `messages.h`, the payload of every message
of a run and which connection carries it, the poll interval of both ends'
threads, and the heartbeat loop both ends run; `stage_copy.h`, the
coordinator's copy of the stage, as of the oldest frame in progress, which
it takes a late worker's snapshot from: the first change set's bytes, until
a later one applies; `change_set_wire.h`, a change set written to and read
from the network, read into a view over storage of its own, or apart, each
prim in storage of its own, as the copy of the stage keeps it;
`wire.h`, the little-endian writer and reader the payloads of both runs are
built with,
which views large arrays in place instead of copying them.

The encoding does not depend on how a compiler lays out a struct, so a
coordinator and its workers may be of different architectures, amd64 and
arm64: the writer and the reader take numbers of fixed width and enums
only, and every struct crosses member by member. The change set's encoder
and decoder name no member: they walk the member lists of the device
module's structs (`include/umbra/device/members.h`) and write or read each
member by its type. The arrays of points, triangles and matrices cross
where they lie, as their bytes, and a check as umbra compiles makes those
bytes the ones member by member writing would give: their numbers one
after another, with no padding.
