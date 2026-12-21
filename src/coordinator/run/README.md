# run

The `run` module is the coordinator node of a distributed render
(`docs/adr/0035-only-the-render-node-renders.md`). It carries a run from
its first frame to its last. The coordinator node orchestrates the render,
and holds no scene, no render index and no device. It reads the render
settings through the USD bridge, `umbra::base::bridge::usd`, without Hydra.
It hands out the passes of each product frame to its render nodes, in the
messages of `protocol`. It folds their partial films into one product film
per product frame. It denoises and writes the products through `image`.

The coordinator node runs over the connections of `transport`. The module
depends on these modules:

- `transport` and `protocol`, of `network`;
- `checkpoint` and `image`, of `coordinator`;
- `film`, `pass`, `product`, `metric` and `provenance`, of `contract`;
- `core`, `quantity`, `identity`, `diagnostic`, `machine`, `thread` and
  `math`, of `base`;
- `bridge::usd`, for the stage;
- `bridge::json`, for the report's line;
- `bridge::oiio`, for the compression its writes report.

`contract` holds the two types the run folds with. `PassLedger` says where
each pass of a product frame is (`include/umbra/contract/pass/pass_ledger.h`).
`ProductFilm` is the product film
(`include/umbra/contract/film/product_film.h`).

The coordinator node opens the stage through the `Scene` of `bridge::usd`.
It reads the render settings at every frame, and the layers the stage used,
for their digests. It closes the stage before the run begins, so it holds no
scene while the run renders. `Scene` keeps OpenUSD's headers inside the
bridge. The coordinator node is thus built without exceptions and RTTI, like
every module but the bridges and four modules of `render/frontend`. It
reaches no Hydra library, no render delegate and no device backend. `forge
lint --only modules` checks this.

Public headers (`include/umbra/coordinator/run/`). Code outside the module
includes only `coordinator_node.h` and `frame_report.h`, from `apps/umbra`.
The other headers but `products.h` are public so that their tests reach
them. A test exercises a module's public interface only (**Testing policy**
in `CONTRIBUTING.md`). Each part is checked apart, such as the choice of T
and the cluster map. A run through `Coordinate` could not reach their edges.

- `coordinator_node.h` owns the coordinator node's theory: joining, handing
  out passes, folding films, frames one after another, losses, checkpoints
  and resume.
  - `Coordinate`: the run of a distributed render with the render nodes
    that connect to it at any time. It accepts a render node only when the
    stage identity of the stage it opened is the coordinator node's
    (`provenance::StageIdentity`). It refuses the others, naming what
    differs.
  - Blocks of passes: each comes from a product frame's ledger. The render
    node's rate, measured from its partial films, and its T size the block.
  - Films: the coordinator node grants one film at a time per product, and
    folds it as its chunks arrive. A film that names a pass its render node
    does not hold loses that render node.
  - Frames one after another: each frame is denoised and written while the
    next renders. The display and the progress lines follow the product
    frames.
  - Losses: the passes of a render node lost or gone are handed out again.
    With a cluster, the run waits for another render node once it has none.
    Without one, the run fails. A frame that fits no device of any render
    node fails the run.
  - Checkpoints: the run writes its checkpoint from its own films every
    interval and as it suspends. It writes the checkpoint too as it loses
    its last render node without a cluster, and as a frame cannot be
    written. A frame that cannot be written fails the run at once.
  - `RunCheckpoints` and `RunRequest::control`: a suspend that stops every
    render node, a cancel, and the resume of a run from its checkpoint.
  - `RunFigures`: what the coordinator node folded, the render nodes that
    joined, and those turned away.
  - `FrameEnded`: each frame's report, once its write has ended and its
    render nodes' figures are in.
  - The tests run against a render node of the render delegate in the same
    process.
- `cancel_confirmation.h`: `CancelConfirmation`, the confirmation of a
  run's cancel. `RunControl` counts a first SIGINT. It starts a cancel that
  stays pending for 5 s of the coordinator node's clock. The countdown shows
  at the end of the progress line, or as one log line off a terminal. A
  second SIGINT within the 5 s requests the cancel. Without one, the cancel
  lapses.
- `cluster_map.h`: `ClusterMap`, what each render node and each of its
  devices did over the run. It is read from the frames' reports and logged
  once the run ends. It gives the passes, their share of the render's
  passes and of the render node's, the rates and the time spent waiting for
  work.
- `film_interval.h`: `FilmIntervalOf` and `FilmCosts`, how the coordinator
  node chooses each render node's film interval T.
  - Each film's cost runs from its grant to its fold, and is smoothed per
    product.
  - T = N·C/f is the shortest interval that keeps the films of the N render
    nodes within f = 10% of the coordinator node's time. T stays from 1 s to
    60 s.
- `frame_report.h`: `FrameReport`, a frame of a distributed render once it
  is over.
  - It holds what the coordinator node measured of each render node, the
    figures each sent, and the writes of the frame's products and
    checkpoints. What it measured includes the time each device ran slowed
    down, from the render node's heartbeats.
  - It gives the frame's summary line, and its hints, each naming the render
    node it is about.
  - It gives the warning of the samples the devices dropped as not finite,
    with their total and the device that dropped the most.
  - It gives the frame's line of the report. `render_nodes` holds every
    render node's raw figures. A lost render node has only what the
    coordinator node measured.
- `product_progress.h`: `ProductProgress`, the passes that a product
  frame's progress line counts. It counts the passes folded. It adds, per
  render node, the passes its heartbeats report finished that no product
  film holds yet. A lost render node's passes are taken back off.
- `products.h`: `ProductsOf`, the render products of a frame as the
  coordinator node writes them. The RenderSettings prim is read without
  Hydra, and described to `product`. `product` converts it as it converts
  the render delegate's
  (`include/umbra/contract/product/settings_products.h`). Each file is then
  resolved against the run's directory, and prepared for writing.

Private headers (`src/coordinator/run/`):

- `members.h`: `Members`, the render nodes of a run, joining and accepted.
  - The listener's thread accepts their connections. Each render node is
    sent the run, and its join is checked against the coordinator node's
    stage identity. A joining render node's heartbeats are heard, and keep
    it joining. A render node silent for kSilence is lost, joining or
    accepted.
  - Every heartbeat's sampled waits go on the process's board of waits,
    under the render node's number and host, for the IO line
    (`include/umbra/base/machine/live_waits.h`). A render node that leaves
    the members leaves the board too.
  - The coordinator node's thread receives in rounds over the connections,
    one message of each at a time.
  - A thread of its own posts each render node heartbeats. A render node
    silent for too long is lost.
  - A watchdog closes a connection whose sends make no progress.
- `member_outbox.h`: `MemberOutbox`, what the coordinator node sends one
  render node from its admission on, on a thread of that render node's own.
  The run, `kAccepted` and a refusal go through it too. The render's thread
  and the heartbeat thread post to it, and never wait on a send. A send that
  stalls to one render node thus delays no message to another, and loses
  only its own render node, joining or accepted.
- `checkpoints.h`: `Checkpoints`, the run's checkpoints on the coordinator
  node. The periodic checkpoint is written on a thread of its own, while the
  coordinator node answers its render nodes. The checkpoint as the run stops
  is written at once.
- `film_display.h`: `FilmDisplay`, a product frame on the display. Between
  two folds, it copies the product film into buffers of the display's own,
  since the buffers swap at every fold. It converts the light to ACEScg.
- `product_frame_state.h`: `ProductFrameState`, a product frame on the
  coordinator node: its ledger of passes and its product film. It makes the
  frame of the run's checkpoint from them, and resumes a product frame from
  a checkpoint.
- `frame_run.h`: `FrameRun`, one frame of the run, round by round. Each
  round acts on one event among the render nodes, until the frame ends.
- `frame_passes.h`: `FramePasses`, the passes of one frame, from the block
  that hands each out to the partial film that folds it.
- `frame_measures.h`: `FrameMeasures`, what the coordinator node measures of
  each render node over one frame. The coordinator node sizes the render
  node's blocks from it, and makes the render node's entry of the frame's
  report.
- `frame_write.h`: `FrameWrite`, the write of a frame folded whole. It
  converts to ACEScg, denoises and writes, on a thread of its own, while the
  next frame renders.
- `run.h`: `Run`, the run once it is prepared. It renders the frames one
  after another. It hands out each frame, writes it while the next renders,
  and then reports it.

`coordinator_node.cc` holds `Coordinate` and the run's preparation. It opens
and reads the stage, reserves the films, and finds where the run starts.
`frame_run.cc`, `frame_passes.cc` and `frame_measures.cc` each define the
class of the header with their name.

The tests are in `tests/coordinator/run/`.
