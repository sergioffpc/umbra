# session

The session: the API a render node opens. `OpenSession` loads a USD stage
into a `Session`. The session renders the stage frame by frame on the render
node's devices, through umbra's render delegate
(`docs/adr/0012-umbra-is-a-hydra-renderer.md`,
`docs/adr/0035-only-the-render-node-renders.md`). It syncs each frame on the
host, one frame ahead of the devices
(`docs/adr/0036-frames-render-one-after-another.md`). It renders a frame on
the devices once the frame is committed.

No OpenUSD type leaves the session. The session merges, denoises and writes
nothing: the coordinator node does. It keeps the frame's figures in
`metric`'s types, and the render node reports them
(`include/umbra/contract/metric/frame_statistics.h`).

The session drives OpenUSD and Hydra. So the module is built as the bridges
are, with RTTI and exceptions
(`docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md`). It catches
every exception at the render delegate's edge
(`include/umbra/render/frontend/delegate/edge.h`). What can fail on
OpenUSD's side goes through the OpenUSD bridge, `bridge::usd`, which opens
the stage.

The module is the top of the render frontend. It creates the render
delegate of `delegate`. It gives the render delegate its committer, which
runs the commit of `commit` against the session's ledger. Its frames render
on the devices of `pipeline`
(`include/umbra/device/pipeline/frame_render.h`).

Public headers (`include/umbra/render/frontend/session/`):

- `session.h`: the API a render node opens.
  - `OpenSession`: opens a stage into a `Session`.
  - `Session`: syncs the stage frame by frame on the host, one frame ahead
    of the devices. It renders each frame on the devices once the frame is
    committed.
  - `ReadRenderPlan`: reads what a render writes, before anything slow.

Sources (`src/render/frontend/session/`):

- The session:
  - `session.cc`: the session. It holds the stage, the scene indices from
    the stage to the render index, and the render index on the render
    delegate. It also holds the ledger that its commits start from.
  - `render_plan.cc`: `ReadRenderPlan`. It reads the render plan from the
    stage's layers, before the stage is loaded and without Hydra.
  - `settings_path.h`: the RenderSettings prim a render uses. A session and
    a render plan choose it the same way.
- Frames:
  - `render_task.h`: the task that runs in `HdEngine::Execute`. It syncs.
    Then it gives the frame in progress what the commit gave. Each
    product's render pass prepares the frame, into the render buffers the
    task creates for it. The task then holds the frame for the devices.
  - `frames_in_progress.h`: the frames in progress, two at most. One is the
    frame the devices render, the other the frame synced ahead. It is the
    one owner of each frame from its sync to its finish. It owns the frame's
    change set and the host copies the change set views. It also owns the
    frame's render settings, render passes, render buffers and statistics.
    It frees the host copies once every device has committed the change
    set. The session and the render task reach a frame only through it.
  - `frames_in_progress.h` also retires a device whose commit runs out of
    memory (`kResourceExhausted`). The device sits out every later frame,
    and gets no change set and no pass. A GPU that fails as it renders sits
    out every later frame too. Its frames count it as sat out.
- Debug lines:
  - `device_lines.h`: the debug lines that break a phase down by device,
    such as each device's commit.
  - `sync_lines.h`: the debug lines of loading the stage and of the sync.

The tests are in `tests/render/frontend/session/`.
