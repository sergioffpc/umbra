# delegate

umbra's render delegate. Through it, a render node renders as a Hydra
renderer (`docs/adr/0012-umbra-is-a-hydra-renderer.md`,
`docs/adr/0035-only-the-render-node-renders.md`). Its prims convert what
they sync into host copies. The render delegate commits the host copies to
every device of the render node
(`docs/adr/0013-devices-render-from-their-own-memory.md`). It renders each
render product through a render pass of its own. The coordinator node hands
out the passes, and the device films go back to it as partial films.

No OpenUSD type leaves the render delegate. The render delegate merges,
denoises and writes nothing: the coordinator node does. It keeps the frame's
figures in `render`'s types, and the render node reports them
(`src/render/README.md`).

The render delegate derives from Hydra's classes. So it is built as the
bridges are, with RTTI and exceptions, and it catches every exception at its
edge (`docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md`). It
includes OpenUSD's headers. What can fail on OpenUSD's side goes through the
OpenUSD bridge, `umbra::ext::usd`, which opens the stage.

Public headers (`include/umbra/delegate/`):

- `session.h`: the API a render node opens.
  - `OpenSession`: opens a stage into a `Session`.
  - `Session`: syncs the stage frame by frame on the host, one frame ahead
    of the devices. It renders each frame on the devices once the frame is
    committed.
  - `ReadRenderPlan`: reads what a render writes, before anything slow.
- `render_settings.h`: `RenderSettings`, the render settings the render
  uses, as the render delegate reads them from the stage. Their render
  products and render vars are `render`'s types
  (`include/umbra/contract/product/render_product.h`).

Sources (`src/delegate/`):

- The session and Hydra:
  - `session.cc`: the session. It holds the stage, the scene indices from
    the stage to the render index, and the render index on the render
    delegate.
  - `render_plan.cc`: `ReadRenderPlan`. It reads the render plan from the
    stage's layers, before the stage is loaded and without Hydra.
  - `settings_path.h`: the RenderSettings prim a render uses. A session and
    a render plan choose it the same way.
  - `edge.h`: the render delegate's edge. Every public function that
    reaches OpenUSD turns what OpenUSD throws into an error there.
  - `hydra.h`: the render delegate. It owns the theory of Hydra and of the
    sync, then commit. It creates the prims, chooses the shutter and the
    dicing view, places the lights, and commits.
  - `scene_index.h`: a prim's data source in the terminal scene index, for
    what the scene delegate API does not give.
- Frames and render passes:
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
    and gets no change set and no pass.
  - `render_pass.h`: the render pass and the render buffers. The render pass
    prepares a product's render. The coordinator node's blocks feed its
    counter, and it takes the device films as partial films. Its render
    buffers hold each partial film as it is merged.
  - `frame_render.h`: the render of a frame's products on every device at
    once. A device moves to the next product as it finds no pass left. It
    goes back to a product it left when that product gets passes later.
    Frames render one after another, and the host finishes each product in
    order. A device that fails halts the render.
  - `device_lines.h`: the debug lines that break a phase down by device,
    such as each device's commit.
- Prims and their sync:
  - `render_settings_prim.h`, `camera_prim.h`, `mesh_prim.h`: the
    RenderSettings, Camera and Mesh prims.
  - `unsupported_prim.h`: the rprims of the types umbra does not take,
    which are only counted.
  - `host_copy.h`: the host copies the prims sync into.
  - `mesh.h`: the sync of a polygon mesh into its host copy.
  - `subdivided_mesh.h`: the sync of a mesh that asks for subdivision, from
    its limit surface.
  - `primvar.h`: reads a primvar into numbers at a rate, for meshes and
    instancers.
  - `instancer.h`, `light.h`: the sync of instancers and lights into their
    host copies.
  - `material.h`: translates a Hydra material network into umbra's neutral
    material network.
  - `material_prim.h`: the Material prim, which translates its network at
    each sync.
  - `own_materials.h`: umbra's own materials, the fallback material and the
    display color material.
  - `sync_counter.h`: the phase the prims count their syncs into. It sums
    the work of each type of prim, and of the dicings, across threads.
  - `sync_lines.h`: the debug lines of loading the stage and of the sync.
- Values read from the stage:
  - `color_space.h`: the color space a stage authors a color or a texture
    in, for materials and lights. A color is converted into ACEScg. A
    texture gets the name of its texels' color space in the OCIO config.
  - `asset.h`: an asset path, which Hydra hands over resolved, read as the
    file on disk it names.
  - `gf.h`: Gf's vectors, quaternions and matrices as the values the host
    copies hold. These are their components, or umbra's points, vectors and
    transforms in the space Hydra gives each in (`PointOf`, `VectorOf`,
    `TransformOf`). The render delegate converts what Hydra hands over, and
    computes with umbra's types past that read
    (`docs/adr/0063-points-vectors-and-transforms-carry-their-space.md`).
  - `meters.h`: `SceneUnits`, a length in the stage's units as Hydra gives
    it, and `ToMeters`, which converts it into meters, as the host copies
    hold lengths. It also gives transforms with their translation in
    meters.
- The commit:
  - `commit.h`, `views.h`: the commit of the host copies to the devices, as
    the change set. When the device component logs at debug level, the
    change set is checked before any device commits it
    (`include/umbra/device/validation/change_set_check.h`).
  - `ledger.h`: the ledger, what the devices hold after a commit. The next
    commit starts from it. It holds a table per kind of prim, by key, with
    dense ids. It runs the change set check when the device component logs
    at debug level.
  - `commit_cameras.h`, `commit_textures.h`, `commit_materials.h`,
    `commit_geometry.h`, `commit_lights.h`: what a commit gives the devices
    of each kind, from the synced prims and the ledger.
    `commit_cameras.h` also warns of a camera whose exposure scale is not
    finite and positive, which renders at a scale of 1.
  - `commit_products.h`: the render products the render settings commit, as
    the coordinator node writes them. It describes the settings prim to
    `render`, which converts it
    (`include/umbra/contract/product/settings_products.h`). It indexes each product's
    camera and places it at the frame.
  - `commit_warnings.h`: the warnings of the commits, each logged once.
  - `commit_description.h`: the debug description of a commit.
- Lights, motion and subdivision:
  - `ies_profile.h`: IES profiles. It reads a profile's file through Ar, and
    fills the light's host copy from what the two parsers give.
  - `ies_photometry.h`, `ies_tilt.h`: the LM-63 format, parsed from a file's
    text. The first parses a profile's photometry into its own type,
    `IesPhotometry`, through OpenUSD's pxrIES. The second parses its TILT
    data. Neither names a host copy or another file of the render delegate.
  - `motion.h`, `motion_samples.h`: motion within the shutter.
  - `subdivision.h`, `dicing.h`: the refinement of subdivision surfaces
    through OpenSubdiv. A surface is diced to the dicing rate, for the view
    of the active camera
    (`docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md`).
  - Behind `subdivision.h`: `subdivision_topology.h` describes the cage to
    OpenSubdiv. `subdivision_refiner.h` holds what a refinement keeps from
    round to round. `subdivision_stencil.h` holds the limit stencil of a
    point. `subdivision_tessellation.cc` tessellates each face of the cage
    into triangles on the limit surface.
