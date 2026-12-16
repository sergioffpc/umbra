# delegate

umbra's render delegate, through which a render node renders as a Hydra
renderer (see `docs/adr/0012-umbra-is-a-hydra-renderer.md`,
`docs/adr/0035-only-the-render-node-renders.md`): its prims convert what they
sync into host copies, which it commits to every device of the render node
(`docs/adr/0013-devices-render-from-their-own-memory.md`), and it renders each
render product through a render pass of its own, its passes handed out by the
coordinator and its device films going back to it as partial films. No OpenUSD
type leaves it. It merges, denoises and writes nothing: the coordinator does.
It keeps the frame's figures, which the render node reports, in `render`'s
types (`src/render/README.md`).

It derives from Hydra's classes, so it is built as the bridges are, with
RTTI and exceptions, and catches every exception at its edge
(`docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md`). It includes
OpenUSD's headers; what can fail on OpenUSD's side goes through the OpenUSD
bridge, `umbra::ext::usd`, which opens its stage.

Public headers (`include/umbra/delegate/`):

- `session.h`: the API a render node opens: `OpenSession` opens a stage
  into a `Session`, which syncs it frame by frame on the host, one frame
  ahead of the devices, and renders each frame on them once committed.
  `ReadRenderPlan` reads what a render writes before anything slow.
- `render_settings.h`: the render settings the render uses, as the delegate
  reads them from the stage, whose render products and render vars are the
  render module's types (`include/umbra/render/render_product.h`).

Sources (`src/delegate/`):

- `session.cc`: the session: the stage, the scene indices from it to the
  render index, and the render index on the delegate.
- `render_plan.cc`: the render plan, `ReadRenderPlan`, read from the
  stage's layers before the stage is loaded and without Hydra.
- `settings_path.h`: the RenderSettings prim a render uses, chosen the
  same way by a session and by a render plan.
- `edge.h`: the delegate's edge, where every public function that reaches
  OpenUSD turns what it throws into an error.
- `device_lines.h`: the debug lines that break a phase down by device: each
  device's commit.
- `hydra.h`: the render delegate, which creates the prims, chooses the
  shutter and the dicing view, places the lights, and commits.
- `render_task.h`: the task that runs in `HdEngine::Execute`: it syncs, then
  gives the frame in progress what the commit gave, has each product's
  render pass prepare it, into the render buffers it creates for the frame,
  and holds the frame for the devices.
- `frames_in_progress.h`: the frames in progress, two at most, the one the
  devices render and the one synced ahead, and the one owner of each from
  its sync to its finish: its change set and the host copies it views,
  which it frees once every device has committed it, its render settings,
  its render passes and render buffers, and its statistics. The session
  and the render task reach a frame only through it. It retires a device
  whose commit runs out of memory (`kResourceExhausted`): the device sits
  out every later frame, given no change set and no pass.
- `render_settings_prim.h`, `camera_prim.h`, `mesh_prim.h`,
  `unsupported_prim.h`: the RenderSettings, Camera and Mesh prims, and the
  rprims of the types umbra does not take, which are only counted.
- `mesh.h`, `instancer.h`, `light.h`, `material.h`: the prims' sync into
  their host copies (`host_copy.h`). `mesh.h` converts a polygon mesh;
  `subdivided_mesh.h` converts a mesh that asks for subdivision, from its
  limit surface; `primvar.h` reads a primvar into numbers at a rate, for
  meshes and instancers. `material.h` translates a Hydra material network
  into umbra's neutral material network; `material_prim.h` holds the
  Material prim, which translates its network at each sync;
  `own_materials.h` builds umbra's own materials, the fallback material
  and the display color material.
- `color_space.h`: the color space a stage authors a color or a texture
  in, as the delegate reads it, for materials and lights: a color
  converted into ACEScg, a texture given the name of its texels' color
  space in the OCIO config. `asset.h`: an asset path, which Hydra hands
  over resolved, read as the file on disk it names.
- `gf.h`: Gf's vectors, quaternions and matrices as the values the host
  copies hold: their components, or umbra's points, vectors and transforms
  in the space Hydra gives each in (`PointOf`, `VectorOf`, `TransformOf`):
  the delegate converts what Hydra hands over to them, and computes with
  them past that read
  (`docs/adr/0063-points-vectors-and-transforms-carry-their-space.md`).
- `meters.h`: `SceneUnits`, a length in the stage's units, as Hydra gives
  it, and `ToMeters`, which converts one into meters, as the host copies
  hold lengths; and transforms with their translation in meters.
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
  the coordinator writes them: the settings prim described to the render
  module, which converts it (`include/umbra/render/settings_products.h`),
  and each product's camera indexed and placed at the frame.
- `commit_warnings.h`: the warnings of the commits, each logged once.
- `commit_description.h`: the debug description of a commit.
- `render_pass.h`: the render pass and the render buffers; it prepares a
  product's render, its counter fed by the coordinator's blocks and its
  device films taken as partial films, which its render buffers hold as
  each is merged.
- `frame_render.h`: the render of a frame's products on every device at
  once, each device moving to the next product as it finds no pass left, and
  going back to one it left that is given passes later, frames one after
  another, and each product finished in order on the host; a device that
  fails halts the render.
- `ies_profile.h`, `ies_photometry.h`, `ies_tilt.h`: IES profiles, the parse
  of their photometry and that of their TILT data.
- `motion.h`, `motion_samples.h`: motion within the shutter.
- `subdivision.h`, `dicing.h`: the refinement of subdivision surfaces
  through OpenSubdiv, diced to the dicing rate for the view of the active
  camera (`docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md`).
  Behind `subdivision.h`, `subdivision_topology.h` describes the cage to
  OpenSubdiv, `subdivision_refiner.h` holds what a refinement keeps from
  round to round, and `subdivision_stencil.h` the limit stencil of a point.
- `sync_counter.h`: the phase the prims count their syncs into, and the
  work of each type of prim and of the dicings, summed across threads.
- `sync_lines.h`: the debug lines of loading the stage and of the sync.
