# delegate

umbra's render delegate, through which umbra renders as a Hydra renderer
(see `docs/adr/0012-umbra-is-a-hydra-renderer.md`): its prims convert what
they sync into host copies, which it commits to every device
(`docs/adr/0013-devices-render-from-their-own-memory.md`), and it renders
each render product through a render pass of its own. No OpenUSD type
leaves it.

It derives from Hydra's classes, so it is built as the bridges are, with
RTTI and exceptions, and catches every exception at its edge
(`docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md`). It includes
OpenUSD's headers; what can fail on OpenUSD's side goes through the OpenUSD
bridge, `umbra::ext::usd`, which opens its stage.

Public headers (`include/umbra/delegate/`):

- `session.h`: the API a render opens: `OpenSession` opens a stage into a
  `Session`, which renders it frame by frame on the devices, and `Display`
  is what shows the products while they render, the whole image at once,
  its noise clearing as the sample passes go.
- `render_settings.h`: the render settings, render products and render vars
  the render uses, as the delegate reads them from the stage.
- `frame_statistics.h`: the figures of a render: each phase's time and
  sizes, per frame and per render product, and the host's peak RSS, which
  the session keeps as each phase ends.
- `hints.h`: the hints a frame's figures fire, with the state of the
  system, when they show that the render waited on something outside umbra:
  each rule, its thresholds, and the remedy it gives.
- `include/umbra/delegate/checkpoint.h`: how a run is asked to suspend or
  cancel, `RunControl`, how its frames end, and what a checkpoint holds of
  its frames in progress, at most two.

Sources (`src/delegate/`):

- `session.cc`: the session: the stage, the scene indices from it to the
  render index, and the render index on the delegate.
- `frame_summary.h`: the info lines that sum up a frame and a render of
  several frames, and the host's peak RSS.
- `device_lines.h`: the debug lines that break a phase down by device: each
  device's commit.
- `hydra.h`: the render delegate, which creates the prims, chooses the
  shutter and the dicing view, places the lights, and commits.
- `render_task.h`: the task that runs in HdEngine::Execute: it syncs, then
  gives the frame in progress what the commit gave, has each product's
  render pass prepare it, into the render buffers it creates for the
  frame, and hands the frame to the devices.
- `frames_in_progress.h`: the frames in progress, two at most, and the one
  owner of each from its sync to its write: its change set and the host
  copies it views, which it frees once every device has committed it, its
  render settings, its render passes and render buffers, its statistics
  and its progress for a checkpoint. The session, the render task and the
  checkpoint reach a frame only through it.
- `buffer_layout.h`: the layout of a product's render buffers, from which
  the render task creates them.
- `render_settings_prim.h`, `camera_prim.h`, `mesh_prim.h`,
  `unsupported_prim.h`: the RenderSettings, Camera and Mesh prims, and the
  rprims of the types umbra does not take, which are only counted.
- `mesh.h`, `instancer.h`, `light.h`, `material.h`: the prims' sync into
  their host copies (`host_copy.h`).
- `gf.h`: Gf's vectors, quaternions and matrices as the numbers the host
  copies hold: their components, or Imath's types (`ImathOf`), which the
  delegate converts what Hydra hands over to and computes with past that
  read (docs/adr/0019-imath-is-the-math-framework.md).
- `meters.h`: lengths in the stage's units in meters, as the host copies
  hold them.
- `scene_index.h`: a prim's data source in the terminal scene index, for
  what the scene delegate API does not give.
- `commit.h`, `views.h`: the commit of the host copies to the devices, as
  the change set, checked before any device commits it when the device
  component logs at debug level (`include/umbra/device/change_set_check.h`).
- `ledger.h`: what the devices hold after a commit, which the next one
  starts from: a held table per kind of prim, by key, with dense ids, and
  the change set check when the device component logs at debug level.
- `commit_cameras.h`, `commit_textures.h`, `commit_materials.h`,
  `commit_geometry.h`, `commit_lights.h`: what a commit gives the devices
  of each kind, from the synced prims and the ledger.
- `commit_products.h`: the render products the render settings commit, as
  the render writes them.
- `commit_warnings.h`: the warnings of the commits, each logged once.
- `commit_description.h`: the debug description of a commit.
- `plural.h`: the words of a count in the messages logged.
- `render_pass.h`: the render pass and the render buffers; it prepares a
  product's render, then merges its films and runs the denoise of its
  color once the devices have rendered it.
- `frame_render.h`: the render of the frames' products on every device at
  once, each device moving to the next product, and to the next frame, as
  it finds no pass left, so that two frames are in progress at most, and
  each product finished in order on the host; it owns the theory of the
  devices running one frame ahead, and halts the render once the run is
  asked to stop.
- `frame_progress.h`: the progress of a frame in progress, product by
  product, and the checkpoint taken from those of the frames in progress
  while the devices render.
- `render_vars.h`: what a render var of each source is, in one table: the
  name of its AOV, the source a device renders for it, its channels and
  whether the denoise reads it; and the image a render product renders.
- `denoiser.h`: the denoise through Open Image Denoise, through the OIDN
  bridge, `umbra::ext::oidn`: the device it runs on, its three filters,
  its buffers and its progress.
- `outputs.h`: the files of the render products.
- `ies_profile.h`, `ies_tilt.h`: IES profiles and their TILT data.
- `motion.h`, `motion_samples.h`: motion within the shutter.
- `subdivision.h`, `dicing.h`: the refinement of subdivision surfaces
  through OpenSubdiv, diced to the dicing rate for the view of the active
  camera (`docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md`).
- `sync_counter.h`: the phase the prims count their syncs into, and the
  work of each type of prim and of the dicings, summed across threads.
- `sync_lines.h`: the debug lines of loading the stage and of the sync.
