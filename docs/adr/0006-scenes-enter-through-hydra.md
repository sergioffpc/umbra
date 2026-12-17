# Scenes enter through Hydra, which only syncs them into umbra's Scene

Superseded by docs/adr/0012-umbra-is-a-hydra-renderer.md.

umbra renders USD scenes. A stage reaches umbra through Hydra 2.0, in this
chain:

1. A `UsdImagingStageSceneIndex` reads the stage.
2. The `usdImaging` and `hdsi` filter chain follows it: purposes,
   visibility, light linking, render settings.
3. The chain feeds an `HdRenderIndex` whose render delegate is umbra's.

Hydra resolves what USD composes into prims a renderer consumes. That covers
instancing, materials, lights and the render settings. The filters are
OpenUSD's own, and umbra does not reimplement them.

Hydra stops at the Scene. The Scene is umbra's description of what is
rendered. The render delegate's prims sync their data into it. One task of
umbra's runs in `HdEngine::Execute`, and it only syncs. The delegate's
`CommitResources` closes the Scene. The integrator reads the Scene and
never sees Hydra. There is no `HdRenderPass`, and there are no
`HdRenderBuffer`s.

umbra creates its render delegate directly, as an object. It does not make
it an `HdRendererPlugin` found through a `plugInfo.json`. The delegate is not
meant for other hosts. A host built against another OpenUSD and another C++
runtime could not load it anyway. umbra does not use `hdx`, whose tasks draw
and present on a GPU. OpenUSD builds `hdx` only with GL support
(`pxr/imaging/hdx/CMakeLists.txt`). umbra's build of OpenUSD
(`third_party/config/OpenUSD.cmake`) leaves GL support off.

The delegate lives in the OpenUSD bridge, `src/ext/usd`, behind
`umbra::ext::usd::LoadScene`. The bridge is the only code that holds
OpenUSD's types, exceptions and RTTI. The Scene lives in `src/scene` and
holds no `pxr` type.

The Scene is immutable once loaded. umbra renders one frame per process, and
the scene does not change during a render. The Scene's units and
conventions are umbra's, whatever the stage's:

- lengths are in meters: the stage's `metersPerUnit` is applied;
- the Scene is not rotated for `upAxis`: only the dome light's orientation
  uses it;
- triangles are wound consistently: `leftHanded` geometry is flipped.

Ar resolves asset paths (textures, `.oso` shaders) inside the bridge. There,
the layer each path comes from anchors it. The Scene holds absolute file
paths only.

## What the Scene holds

- **The render settings**: the `UsdRender` prim the render uses, with its
  camera, its resolution and its render products. A render product is an
  image file the render writes. It holds render vars, each one quantity per
  pixel, such as the color (`color`). The Scene says render var, not AOV.
- **Prototypes and instances**: instancing is kept, not flattened. A
  prototype is geometry held once. An instance places a prototype with its
  transform. The instance also holds its own material and primvars when it
  has them. A mesh that is not instanced is a prototype with one instance.
  Every light lights every instance: the Scene holds no light or shadow
  linking (docs/adr/0009-lights-light-everything.md).
- **Materials**, as neutral material networks
  (docs/adr/0008-materials-cross-as-neutral-networks.md), each held once. A
  prototype refers to its own material and to those of its GeomSubsets. The
  materials hold their colors in ACEScg. They hold their textures as
  absolute files with their color spaces
  (docs/adr/0007-spectral-rendering-from-acescg.md).
- **Lights**, UsdLux's. Each light holds its shape in meters, its emission
  and its transform. The shape is a sphere, a rectangle, a disk, a
  cylinder, a distant light or a dome. Lights are physical: the Scene holds
  none of UsdLux's artistic controls
  (docs/adr/0010-lights-are-physical.md).
- **The shutter**: the interval a frame integrates, from the camera's
  `shutter:open` to its `shutter:close`, relative to the frame. Within the
  shutter, the Scene holds **motion samples** for the prims that move.
  Motion samples are the values of a transform or of a mesh's points at
  equally spaced times.

## Consequences

- The integrator, the BVHs and the GPU module depend on the Scene alone. None
  of them therefore includes an OpenUSD header.
- Hydra's change tracking is used once, to load. A scene that changes during
  a render, as in an interactive viewer, is not supported.
- umbra cannot be used as a Hydra renderer in other hosts (usdview, a DCC).
