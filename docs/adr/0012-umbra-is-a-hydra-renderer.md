# umbra is a Hydra renderer: prims sync into each device's render data

This decision supersedes docs/adr/0006-scenes-enter-through-hydra.md. It
also revises docs/adr/0004-render-devices.md on where the geometry lives.
Later ADRs revise it:

- docs/adr/0013-devices-render-from-their-own-memory.md. Every device keeps
  its own copy of what the prims convert. The prims keep theirs only until
  the devices have committed them.
- docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md. The
  devices take a render product's sample passes from one counter. Each
  device renders into a film of its own. The render pass merges the films
  into the render buffers.
- docs/adr/0027-devices-run-one-frame-ahead.md. Each device commits a frame
  and renders its products on a thread of its own, outside the render
  pass. Meanwhile `HdEngine::Execute` returns and the next frame syncs.
  ADR 0027 is superseded by docs/adr/0036-frames-render-one-after-another.md.
  Under ADR 0036, a render node syncs one frame ahead. Its devices commit a
  frame once the coordinator announces it.
- docs/adr/0030-a-run-writes-into-its-own-directory.md. A product's
  relative name resolves against the run's directory.
- docs/adr/0035-only-the-render-node-renders.md. In a distributed render,
  only the render node is a Hydra renderer.
- docs/adr/0041-lights-link-and-prims-choose-their-rays.md, which
  supersedes docs/adr/0009-lights-light-everything.md. Lights honor their
  linking, and prims choose the rays that see them.

umbra renders USD stages as a Hydra renderer. A stage reaches umbra through
Hydra 2.0:

1. A `UsdImagingStageSceneIndex` reads the stage.
2. The `usdImaging` and `hdsi` filter chain follows it. The filters handle
   purposes, visibility, light linking, render settings and implicit
   surfaces.
3. The chain feeds an `HdRenderIndex` whose render delegate is umbra's.

Hydra resolves what USD composes into prims a renderer consumes. What USD
composes includes instancing, materials, lights and the render settings.
The filters are OpenUSD's own, and umbra does not reimplement them.

No Scene sits between Hydra and the devices. When a prim of the render
delegate syncs, it converts what it receives into umbra's types. The types
are laid out for the devices: one array per attribute, aligned for upload.
The prim hands the result to every device the render uses. Each device
builds its render data from it
(docs/adr/0013-devices-render-from-their-own-memory.md).

A device's render data is its acceleration structures and the buffers its
kernels shade from. The acceleration structures are Embree's BVHs on a CPU
device, and OptiX's GAS and IAS on a GPU. The integrator reads only render
data and holds no OpenUSD type. OpenUSD stays in the bridge, `src/ext/usd`,
and in the render delegate, `src/delegate`. They are the only code that
holds OpenUSD's types, exceptions and RTTI.

The prims hand the devices:

- prototypes and instances, with instancing kept rather than flattened;
- materials, as neutral material networks
  (docs/adr/0008-materials-cross-as-neutral-networks.md);
- lights, which are physical (docs/adr/0010-lights-are-physical.md) and
  light everything (docs/adr/0009-lights-light-everything.md);
- the shutter, and the motion samples of the prims that move within it.

The units and conventions the devices receive are umbra's, whatever the
stage's:

- Lengths are in meters, because the stage's `metersPerUnit` is applied.
- Geometry is not rotated for `upAxis`. Only the dome light's orientation
  uses it.
- Triangles are wound consistently, because `leftHanded` geometry is
  flipped.
- Ar resolves asset paths (textures, `.oso` shaders) in the render
  delegate, against the layer each one comes from. Devices receive
  absolute file paths only.

## Hydra lives for the whole render

The stage, the render index and the prims stay alive until the process
ends. Each device keeps its own copy of what the prims convert, in its own
memory (docs/adr/0013-devices-render-from-their-own-memory.md).

umbra's `HdRenderPass` prepares a render product for the devices. The
devices run the integrator on the frame pipeline's threads, not inside the
render pass. Each device renders into a film of its own.
`HdEngine::Execute` returns while they render. Once every device has
returned from the product, the render pass merges their films. It merges
them into umbra's `HdRenderBuffer`s, one per render var, in host memory.

## The CLI is the only host

umbra creates its render delegate directly, as an object. It is not an
`HdRendererPlugin` found through a `plugInfo.json`. The delegate is not
meant for other hosts. A host built against another OpenUSD and another
C++ runtime could not load it anyway. umbra does not use `hdx`, whose tasks
draw and present on a GPU. OpenUSD builds `hdx` only with GL support
(`pxr/imaging/hdx/CMakeLists.txt`), and umbra's build of OpenUSD
(`third_party/config/OpenUSD.cmake`) leaves GL off.

A process renders a range of frames, through a session the CLI opens. For
each frame, the session:

1. Sets the time of the stage scene index.
2. Runs `HdEngine::Execute` with umbra's task. The task syncs the dirty
   prims and builds their change set. It has a render pass prepare each
   render product. `HdEngine::Execute` then returns while the devices commit
   the frame and render its products.
3. Finishes the frame once the devices have returned from its products.
   Each product is merged, and denoised when it asks for it.

The CLI then reads the render buffers and writes the render products.

Between frames, Hydra's change tracking syncs only the prims that changed.
The stage, the textures and the static geometry are loaded once. Each
device adds, updates or removes the render data of a prim. It refits or
rebuilds only the structures of the prims that changed.

## Considered options

- **A Scene between Hydra and the devices**, as ADR 0006 had it. The prims
  synced once into an immutable Scene. Hydra was torn down. The devices
  built their render data from the Scene. That layout costs one more step
  at load. It also leaves nothing to sync incrementally. Every frame would
  then need a process that loads the stage again.
- **The integrator reading Hydra's prims** for shading data. Device code
  cannot read Hydra's prims. A GPU would need its own copy anyway, and
  OpenUSD would reach the integrator.
- **A renderer plugin for usdview and DCCs.** A plugin needs `hdx` and GL,
  and a build against each host's OpenUSD and C++ runtime.
- **The render pass writing the render products.** That would save one copy
  of the film per frame. Instead, the CLI acts as the host and reads the
  render buffers, as any Hydra host does. That keeps the render pass free
  of files.

## Consequences

- The stage, the render index and the prims stay in memory during the
  render. That memory is the price of rendering a sequence without loading
  the stage again for every frame.
- Render data is updatable per prim, so a device cannot build its
  structures once and treat them as frozen.
- Where ADRs 0007 to 0010 say what the Scene holds, the devices' render
  data now holds it.
- umbra cannot be used as a Hydra renderer in other hosts (usdview, a DCC).
  Its render pass and render buffers are the ones such a host would drive.
