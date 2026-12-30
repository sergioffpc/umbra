# session

The `session` module is the way in to the render frontend. A render node calls
`OpenSession` with the path of a USD file. It gets a `Session`, which renders the
scene frame by frame on the render node's devices.

The scene, once OpenUSD has read its files, is a tree of objects: the stage. The
session opens the stage once and keeps it open for the whole run. So each frame
after the first converts only what changed since the frame before.

## A frame, step by step

1. The host syncs the frame (`Session::StartFrame`). Hydra, OpenUSD's framework
   for renderers, finds the objects that changed. umbra's render delegate
   converts them into its own form
   (`docs/adr/0012-umbra-is-a-hydra-renderer.md`).
2. The render node commits the frame (`Session::CommitFrame`). Each device copies
   what changed into its own memory, and begins to render.
3. The host syncs the next frame meanwhile, so that the devices do not wait for
   it (`docs/adr/0036-frames-render-one-after-another.md`). A guided frame's
   devices first trace its learning phase, then take its guiding field
   (`include/umbra/contract/pass/learning.h`).
4. The render node finishes the frame (`Session::FinishFrame`), once every device
   is done with it.

The coordinator node, the process that directs the render, hands out the work of
each image. It also folds and writes the images. The session does none
of that (`docs/adr/0035-only-the-render-node-renders.md`). The session keeps the
frame's figures in `metric`'s types, and the render node reports them
(`include/umbra/contract/metric/frame_statistics.h`).

## The module

The session drives OpenUSD and Hydra, which throw exceptions. So the module is
built as the bridges are, with RTTI and exceptions
(`docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md`). No exception and
no OpenUSD type leaves it. It catches every exception at the render delegate's
edge (`include/umbra/render/frontend/delegate/edge.h`). It opens the stage
through the OpenUSD bridge, `bridge::usd`. It reads a learning phase's guiding
field through `guiding`, of the render backend, with the largest κ that the
Open PGL bridge, `bridge::openpgl`, says Open PGL writes.

The module is the top of the render frontend, and joins its other parts:

- it creates the render delegate of `delegate`;
- it gives the render delegate its committer, the function that builds each
  frame's change set. That function runs the commit of `commit` against the
  session's ledger, the record of what the devices hold;
- it renders its frames on the devices through the frame pipeline of `pipeline`
  (`include/umbra/device/pipeline/frame_render.h`).

Public headers (`include/umbra/render/frontend/session/`):

- `session.h`: the API a render node opens. This file owns what a session is,
  and what a render plan is.
  - `OpenSession`: opens a stage into a `Session`.
  - `Session`: syncs, commits and finishes the frames.
  - `FindRenderSettings`: finds the render settings that a name chooses.
  - `ReadRenderPlan`: reads what a render writes, before anything slow.
- `frame_estimate.h`: `FrameEstimate`, what `Session::EstimateFrame` gives of
  a frame that a session without render passes syncs only to estimate: each
  device's memory estimate, the paths that place each prototype, and the
  meshes it diced. This file owns the frame estimate.
- `memory_hints.h`: the hints of `umbra check` for a frame that may not fit a
  device. `DicingHint` gives the dicing rate that brings the largest diced
  mesh down enough, and `TextureSizeHint` the size of a texture that the
  image shows no larger.

Sources (`src/render/frontend/session/`):

- The session:
  - `session.cc`: the session. It holds the stage, and the scene indices, the
    chain of filters through which Hydra reads the stage. It holds the render
    index, Hydra's table of the prims, on the render delegate. It also holds the
    ledger that its commits start from.
  - `render_plan.cc`: `FindRenderSettings` and `ReadRenderPlan`. They read the
    stage's layers, before the stage is loaded and without Hydra.
  - `settings_path.h`: the RenderSettings prim a render uses. A session and
    a render plan choose it the same way.
  - `session_state.h`: what a session holds, which `session.cc` and
    `frame_estimate.cc` share.
  - `frame_estimate.cc`: `Session::EstimateFrame`. Before each frame, it
    forgets the render index, the scene indices and the ledger of the frame
    before, so that the commit builds the change set of the whole frame. It
    hands the change set to each device's estimate, and finishes the frame
    without a commit.
  - `memory_hints.cc`: the rules of `memory_hints.h`.
- Frames:
  - `render_task.h`: the render task, umbra's own code in the middle of Hydra's
    run of a frame. In the sync, it chooses what the meshes depend on, such as
    the shutter. After the commit's build, it gives the frame in progress what
    the build gave. It prepares each product's render pass and render buffers.
    Then it holds the frame until the devices may have it.
  - `frames_in_progress.h`: the frames in progress, two at most. One is the
    frame the devices render, the other the frame synced ahead. It is the
    one owner of each frame from its sync to its finish:
    - It owns the frame's change set, render settings, render passes, render
      buffers and statistics. The session and the render task reach a frame only
      through it.
    - It frees the host copies once every device has committed the change set.
    - It warns once as a device's commit runs out of memory
      (`kResourceExhausted`), with the bytes the device held as it failed and
      their largest kinds. The frame pipeline keeps the device from every
      later frame, as it does a GPU that fails as it renders, so the device
      gets no change set and no pass. Its frames count it as sat out.
  - `learning_render.h`: the learning phase of a guided frame on the render
    node's devices. The devices take the units of a round from one counter,
    trace them (`Device::Learn`), and send their light samples. In a round
    for a display, the colors of the units add up into each camera's small
    image, which goes out once the round is traced. Then each device takes
    the frame's field, or none, before its first product.
- Debug lines:
  - `device_lines.h`: the debug lines that break a phase down by device,
    such as each device's commit.
  - `sync_lines.h`: the debug lines of loading the stage and of the sync.

The tests are in `tests/render/frontend/session/`, and the benchmarks in
`bench/render/frontend/session/`.
