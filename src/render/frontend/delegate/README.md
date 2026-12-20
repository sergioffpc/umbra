# delegate

umbra's render delegate: umbra's side of Hydra. Through it, a render node
renders as a Hydra renderer (`docs/adr/0012-umbra-is-a-hydra-renderer.md`,
`docs/adr/0035-only-the-render-node-renders.md`). The module holds what
Hydra creates and calls. That is the render delegate, its prims, and the
render settings, render passes and render buffers. Its prims convert what
they sync into host copies, which `scene` declares
(`include/umbra/render/frontend/scene/host_copy.h`). It renders each render
product through a render pass of its own. The coordinator node hands out the
passes, and the device films go back to it as partial films.

The module commits nothing itself. Once Hydra has synced the prims, the
render delegate calls a committer, a function that the session gives it.
`commit` builds the change set there, and `session` drives the frames
(`src/render/frontend/commit/README.md`,
`src/render/frontend/session/README.md`).

The render delegate derives from Hydra's classes. So the module is built as
the bridges are, with RTTI and exceptions
(`docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md`). It includes
OpenUSD's headers, and most of its public headers name OpenUSD's types.
Only `commit` and `session` include those headers, and both are built the
same way. `session` catches every exception at the render delegate's edge
(`edge.h`).

Inside the render frontend, the module depends on `ies`, `scene` and
`subdivision`. It depends on `pipeline`, for the devices that its render
passes render on (`include/umbra/device/pipeline/frame_render.h`). Its
products, films, passes, render data and figures are the types of `product`,
`film`, `pass`, `prim` and `metric`.

Public headers (`include/umbra/render/frontend/delegate/`):

- Hydra and its objects:
  - `hydra.h`: the render delegate. It owns the theory of Hydra and of the
    sync, then commit. It creates the prims, chooses the shutter and the
    dicing view, and places the lights. Its `CommitResources` calls the
    committer.
  - `edge.h`: the render delegate's edge. Every public function that
    reaches OpenUSD turns what OpenUSD throws into an error there.
  - `render_settings.h`: `RenderSettings`, the render settings the render
    uses, as the render delegate reads them from the stage. Their render
    products and render vars are `product`'s types
    (`include/umbra/contract/product/render_product.h`).
  - `render_pass.h`: the render pass and the render buffers. The render pass
    prepares a product's render. The coordinator node's blocks feed its
    counter, and it takes the device films as partial films. Its render
    buffers hold each partial film as it is merged. Its host films carry
    from frame to frame: they take the memory of the product's frame
    before, and give theirs to the next frame of the product once its last
    partial film is sent. The render delegate holds the `FilmCarry` that
    pairs the two (`include/umbra/contract/film/film_carry.h`), and the
    render task tells it how many products each frame has.
- Prims and their sync:
  - `render_settings_prim.h`, `camera_prim.h`, `mesh_prim.h`: the
    RenderSettings, Camera and Mesh prims.
  - `unsupported_prim.h`: the rprims of the types umbra does not take,
    which are only counted.
  - `mesh.h`: the sync of a polygon mesh into its host copy.
  - `primvar.h`: reads a primvar into numbers at a rate, for meshes and
    instancers.
  - `instancer.h`, `light.h`: the sync of instancers and lights into their
    host copies. `light.h` owns the units of light.
  - `material.h`: translates a Hydra material network into umbra's neutral
    material network.
  - `material_prim.h`: the Material prim, which translates its network at
    each sync.
  - `own_materials.h`: umbra's own materials, the fallback material and the
    display color material.
  - `sync_counter.h`: the phase the prims count their syncs into. It sums
    the work of each type of prim, and of the dicings, across threads.
- Values read from the stage:
  - `gf.h`: Gf's vectors, quaternions and matrices as the values the host
    copies hold. These are their components, or umbra's points, vectors and
    transforms in the space Hydra gives each in (`PointOf`, `VectorOf`,
    `TransformOf`). The render delegate converts what Hydra hands over, and
    computes with umbra's types past that read
    (`docs/adr/0063-points-vectors-and-transforms-carry-their-space.md`).
  - `meters.h`: `SceneUnits`, a length in the stage's units as Hydra gives
    it, and `MetersPerUnit`, the stage's scale. `ToMeters` converts a length
    into meters, as the host copies hold lengths, and `PointInMeters` a
    point. It also gives transforms with their translation in meters. It is
    the one place the stage's scale is applied.
- Motion:
  - `motion.h`: motion within the shutter. It reads the samples Hydra gives
    of a transform or of points, and resamples them over the shutter. It
    owns motion blur and the blend of transforms.
  - `motion_samples.h`: how many motion samples a value gets over the
    shutter, and the value at each of them. A sample's time is a
    `FrameOffset`. Hydra's own time, a float, converts at its two named
    functions.

Sources (`src/render/frontend/delegate/`):

- `scene_index.h`: a prim's data source in the terminal scene index, for
  what the scene delegate API does not give.
- `subdivided_mesh.h`: the sync of a mesh that asks for subdivision, from
  its limit surface. `subdivision` refines the surface
  (`include/umbra/render/frontend/subdivision/subdivision.h`).
- `color_space.h`: the color space a stage authors a color or a texture in,
  for materials and lights. A color is converted into ACEScg. A texture gets
  the name of its texels' color space in the OCIO config.
- `asset.h`: an asset path, which Hydra hands over resolved, read as the
  file on disk it names.
- `ies_profile.h`: IES profiles. It reads a profile's file through Ar, and
  fills the light's host copy from what the two parsers of `ies` give
  (`src/render/frontend/ies/README.md`). It owns what a profile is.

The tests are in `tests/render/frontend/delegate/`.
