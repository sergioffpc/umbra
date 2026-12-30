# run

The `run` module is the coordinator node: the process of umbra that directs a
render, and renders nothing itself
(`docs/adr/0035-only-the-render-node-renders.md`). It takes a run from its
first frame to its last:

1. It reads from the scene which images there are to render, and closes the
   scene.
2. It hands out the work to the render nodes, which are other processes, often
   on other machines (`include/umbra/network/service/render_node.h`).
3. It adds up what they send back.
4. It writes the images, with their noise. `umbra denoise` takes the noise out
   later.
5. It reports what the frame cost.

When a render node fails, it gives that render node's work to the others. When
the run stops early, it can go on later from its checkpoints. A run may also
stop every frame at an earlier pass, for a first look at the whole sequence.

`include/umbra/coordinator/run/coordinator_node.h` explains all of this. Start
there.

## What it uses

- `transport`, `protocol` and `service`, of `network`, for the connections,
  the messages, and the outbox through which it sends to each render node
  (`include/umbra/network/service/outbox.h`);
- `checkpoint` and `image`, of `coordinator`, for the checkpoint's file, the
  images and the display;
- `film`, `pass`, `product`, `metric` and `stage_identity`, of `contract`, for
  what the coordinator node and the render nodes agree on. `ProductFilm` adds
  the results up (`include/umbra/contract/film/product_film.h`);
- `stage_digest`, of `contract`, which computes the stage identity of the
  coordinator node's stage;
- `core`, `quantity`, `identity`, `diagnostic`, `machine`, `thread` and `math`,
  of `base`;
- `bridge::usd`, to read the scene, `bridge::json`, for the report,
  `bridge::oiio`, for the name of the compression that the report gives, and
  `bridge::openpgl`, to train the guiding field.

The coordinator node reads the scene through the `Scene` of `bridge::usd`,
which keeps OpenUSD's headers inside the bridge. So the module is built without
exceptions and RTTI, like most of umbra. It reaches no Hydra library, no render
delegate and no device backend. `forge lint --only modules` checks this.

## Public headers

They are in `include/umbra/coordinator/run/`. `apps/umbra` includes only
`coordinator_node.h` and `frame_report.h`. The others are public so that tests
reach them, since a test uses a module's public interface only (**Testing
policy** in `CONTRIBUTING.md`).

- `coordinator_node.h`: `Coordinate` runs a render with the render nodes that
  connect. The file explains the run: how a render node joins, how the passes
  are handed out, how one frame is written while the next renders, and what
  happens on a loss, a suspend, a cancel and a crash.
- `film_interval.h`: `FilmIntervalOf` and `FilmCosts` choose T, how often a
  render node sends its results. T is the shortest time, from 1 s to 60 s, with
  which receiving and adding up the results takes at most a tenth of the
  coordinator node's time.
- `product_progress.h`: `ProductProgress` counts how many passes of an image
  are rendered, for its progress line. It also counts those that are rendered
  and not sent, which the heartbeats tell.
- `cancel_confirmation.h`: `CancelConfirmation` cancels a run only when a
  second Ctrl-C follows the first within 5 s.
- `frame_report.h`: `FrameReport` is what is known of a frame once it is over.
  The summary in the log, the file `stats.<frame>.json` and the hints are made
  from it.
- `cluster_map.h`: `ClusterMap` is a table of what each render node and each
  device did over the whole run. It is logged as the run ends.
- `products.h`: `ProductsOf` gives the image files of a frame, by the same
  rules that the render nodes use. `DenoiseWarnings` names the products that
  `umbra denoise` cannot denoise, for the warnings with which a run starts.

## Private headers

They are in `src/coordinator/run/`.

- The run and its frames:
  - `run.h`: `Run` takes a prepared run through its frames, one after another.
  - `run_start.h`: `StartOf` finds what is left to do of each frame, from the
    files in the run directory.
  - `frame_run.h`: `FrameRun` runs one frame, in rounds. Each round acts on at
    most one event from the render nodes.
  - `frame_passes.h`: `FramePasses` hands out the passes of a frame, and adds up
    the results. It holds the zone requests of a guided frame until its field
    has gone out. It shows the small images of the learning phase on the
    display until the frame's own pixels replace them.
  - `pass_ledger.h`: `PassLedger`, where each pass of each zone of a product
    frame is: not handed out, held by a render node, returned, or folded. It
    counts the passes of each image tile in each place. Passes that a device
    lost return once no render node holds earlier passes of those image tiles.
  - `frame_learning.h`: `FrameLearning` runs a guided frame's learning phase:
    it asks the own render node for each round, trains the field on a thread
    of its own, and sends it to every render node. In a run with a display, it
    puts the small images that the own render node sends back together.
    `CheckGuidedFramesLearn` fails a run that has a guided frame and no own
    render node to learn on.
  - `guiding_report.h`: the summary line and the stats object of a frame's
    learning phase.
  - `frame_measures.h`: `FrameMeasures` measures how fast each render node is,
    and what its results cost to receive.
  - `frame_write.h`: `FrameWrite` writes a frame on a thread of its own, while
    the next one renders.
  - `product_frame_state.h`: `ProductFrameState` holds one image of one frame:
    its passes and its result so far. It also goes into a checkpoint from here,
    and comes back from one.
  - `cancel_watch.h`: `CancelWatch` looks for a Ctrl-C on a thread of its own,
    while the stage opens and no frame has begun.
- The render nodes:
  - `members.h`: `Members` holds the render nodes, from their connection until
    they are gone. It finds those that are lost, and has the threads that keep
    the connections alive. Each render node has an outbox, which sends the
    messages to it on a thread of its own. So a render node that stops reading
    holds up no other.
  - `hang_watch.h`: `HangWatch` times how long a render node that the
    coordinator node hears sends nothing of what the run waits for. A suspend
    loses such a render node, and a learning phase fails.
- What goes out:
  - `checkpoints.h`: `Checkpoints` decides when a checkpoint is due, and writes
    it, on a thread of its own while the run renders. It deletes those of the
    finished frames.
  - `film_display.h`: `FilmDisplay` shows an image on the display while it
    renders.
  - `device_report.h`: what a device did in a frame, as the report holds it.

`coordinator_node.cc` holds `Coordinate`, and prepares the run: it reads the
scene, reserves the memory, and finds the frame to start at.

The tests are in `tests/coordinator/run/`.
