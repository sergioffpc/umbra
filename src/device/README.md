# device

What a device builds its render data from, and the interface every device
implements (see `docs/adr/0013-devices-render-from-their-own-memory.md`). It
holds no OpenUSD type and owns no host copy: the render delegate,
`umbra::delegate`, converts what its prims sync into host copies, and hands
every device views of them at each commit.

The devices implement its interface in modules of their own, which depend
on it and never the reverse: the CPU device is `umbra::device::cpu`
(`src/device/cpu/`), and the GPU device `umbra::device::gpu`
(`src/device/gpu/`).

Its points, vectors, directions, normals and transforms are `umbra::math`'s,
typed by their coordinate space
(`docs/adr/0063-points-vectors-and-transforms-carry-their-space.md`); its
colors, 2D vectors and boxes are Imath's. The single-source code
compiles both for the GPU too, and converts to a device's own layout, such
as OptiX's `float3`, where it crosses to it.

Public headers (`include/umbra/device/`):

- `render_data.h`: the views of what a device builds its render data from:
  prototypes with their instances, lights, cameras, material networks and
  textures, each named by a dense id per kind. Each attribute is one array:
  points are `Float3`, an object-space point of `umbra::math` padded to a
  16-byte stride, one array per motion sample, transforms are
  `umbra::math`'s, in double, typed from the object's, the light's or the
  camera's space to the world's, for row vectors, and every numeric array is
  aligned to 16 bytes. Each struct lists its members beside its definition.
  It owns the units and conventions of render data, and includes the views
  of each kind from a header of its own:
  - `prim_id.h`: the dense id of each kind of prim, and `PrimId`, any of
    them.
  - `color.h`: a color in ACEScg, with or without an alpha.
  - `primvar.h`: a primvar, values per point, per face, per corner or for
    the whole mesh, and the rates they map at.
  - `instance.h`: an instance, a placement of a prototype or of a light,
    its transforms typed from the object's or the light's space to the
    world's.
  - `emission.h`: the light a mesh's surface emits, and whether an emission
    is normalized by its light's size.
  - `prototype.h`: a prototype, a triangle mesh with its instances, its
    `Float3` points and its triangles.
  - `texture.h`: a texture, a file with the color space of its texels.
  - `material_network.h`: a material network, its nodes, parameters and
    connections.
  - `light.h`: a light, its six shapes and the portal, and its IES profile.
  - `camera.h`: a camera and its projection.
- `change_set.h`: the change set of a commit, the prims added, updated and
  removed by id, with the change flags of an updated prototype, and
  `kPrototypeMemberChanges`, the flags that give each member of a
  prototype, by which the change set check applies an update in part.
- `members.h`: member lists, how each struct of `render_data.h` and
  `change_set.h` names its members once, as `Members`, for the walks that
  visit every member: the wire's encoder and decoder, and the change set
  check's digest. A list binds its struct with a structured binding, so a
  member added to the struct and not to its list fails to compile, and each
  walk checks, as it compiles, that the list hands on every member it
  binds (`ListsEveryMember`).
- `device.h`: the `Device` interface, which commits a change set into the
  device's own memory and renders a render product from it. A commit that
  runs out of memory fails with `kResourceExhausted`, and the device then
  sits out the rest of the run.
  `DeviceName` names every device, `cpu<node>` and `gpu<ordinal>`.
  `Device::last_commit` hands back the figures a device counted of its last
  commit.
- `frame_parameters.h`: the frame parameters a device receives for each
  product besides render data: its shutter, its camera, its image, its
  samples per pixel, the vars it renders and when it copies its film to the
  host. It is apart from `device.h` so that the GPU module's ABI includes it
  without the `Device` interface.
- `product_passes.h`: `ProductPasses`, where a frame's products take their
  passes and send their films when another machine hands the passes out,
  as on a render node, and `PartialFilms`, which merges the films a render
  node's devices hand over, swap and zero, into its partial films.
- `pass_counter.h`: `PassCounter`, the counter every device takes the
  product's sample passes from, in batches, each pass one sample of every
  pixel of its data window, the last batch cut at the samples per pixel;
  `PassCounter::ForEachBatch` is the loop every device takes its batches
  with, which counts each batch in the product's progress phase and, when
  the device's `BatchLog` records, keeps its first pass, passes and time
  there. The counter takes no lock: a device that finds every pass taken is
  done. `Stop` ends the product early, as a device's failure does. A
  `PassFeed` can stand between the counter and the devices: a counter made
  over one hands out the feed's passes instead of its own, which is how a
  render node feeds its devices the blocks of passes it receives
  (`include/umbra/remote/blocks.h`). A counter made from the passes a
  checkpoint holds hands out only the others. A feed about to wait for
  passes first has the device hand its film over (`FeedIdle`,
  `FilmHandOff::BeforeWait`), so that on a render node the passes it
  rendered go while it waits.
- `pass_ranges.h`: `PassRanges`, the passes a film holds, as sorted,
  disjoint ranges, which a checkpoint keeps with each film.
- `batch_log.h`: `BatchLog`, a device's record of the batches it renders
  of a product, each batch's first pass, passes and time, for the trace the
  render pass writes after the render.
- `host_film.h`: a device hands its film and the ranges of passes it
  holds to a `HostFilm` through a `FilmHandOff`, after its last batch and
  after a batch when a render node's partial film raises a `CopyRequest`,
  and `TakeFilms` merges the devices' films into the render buffers and
  a count plane, each pixel the mean of their means weighted by their
  counts of it, each plane as its fold kind says (`FoldPixels`), in the
  devices' order, with the ranges of the passes merged
  (`docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md`,
  `docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md`).
  `MergeFilm` merges one film into render buffers already holding a merge
  of others, the step `TakeFilms` repeats. On a render node, a
  `FilmSchedule` in the frame parameters makes the hand-off swap and zero:
  the device hands its film over when a partial film is due and restarts
  it at zero passes, and `HostFilm::Add` adds each hand-over to what the
  host holds, which `TakeFilms` empties as it merges it.
- `device_threads.h`: `OnEachDevice`, how every device commits and
  renders at the same time, each on a host thread of its own, with the
  first failure in the devices' order reported after every device has
  finished. The render delegate drives a render node's devices with it.
- `commit_figures.h`: `CommitFigures`, what a device counts of its own
  commit: the bytes its allocations hold after it, those it copied, its
  bottom-level structures kept, refitted and rebuilt, its top level's
  instances, and the time of each part
  (`docs/adr/0023-phases-are-timed-and-reported.md`). Plain data, which
  crosses the GPU module's ABI as it is.
- `id_table.h`: header-only, for the GPU module too. `IdTable`, the prims
  of one kind a device holds by id, each at an address that stays put
  until its id is removed, and `ApplyIds`, how every device applies the
  ids of a change set to it: it drops the ids removed, checks that it
  holds each id updated, once, and holds each id added, which must be
  free, with a value made anew for the device to fill, every id below
  the count of its kind. It returns an `IdFault` with the id.
  `FrameCameraModel` makes a render product's camera model from the
  cameras a device holds.
- `held_prims.h`: how the CPU and GPU devices word what goes wrong with
  the prims they hold, and find and tabulate them by id: `MessageOf`
  words an `IdFault` as the prim's kind, its id and the rule it breaks
  ("prototype 7 is updated twice"), `ApplyKindIds` applies a kind's ids
  with that message, `HeldIn` finds a prim held or says it is not, and
  `ValuesById` lays out a value per id, such as each light's color, with
  a fallback for an id nothing holds. A change set whose ids do not apply
  fails the CPU and GPU devices with the same message; the GPU module
  builds `held_prims.cc` in.
- `accel_update.h`: `PlanAccelUpdate`, how every device decides, at an
  update, to keep, refit or rebuild a prototype's acceleration structure,
  and why: it rebuilds it when the topology changes, when it was built for
  tracing alone, when the number of motion samples or of points changes,
  and after `kMaxRefits`, 8, refits in a row, since every refit loosens its
  bounds. Each device builds, refits and logs in its own way; the GPU
  module builds `accel_update.cc` in.
- `image.h`: the image of a render product: its resolution, its data
  window, the pixels whose centers lie in its dataWindowNDC, the quantity
  each of its render vars holds (color, depth, normal and albedo), and how a
  camera's aperture conforms to it.
- `camera_rays.h`: the camera model a device makes once per product, its
  camera-to-world transforms typed from camera to world space, and
  `GenerateRay`, single-source, the ray through a pixel at its samples, a
  point and a vector in world space: the pixel filter's offset, the point of
  a thin lens and the time within the shutter. `CameraToNdc` gives OpenEXR's
  worldToNDC.
- `pixel_filter.h`: the pixel filter, single-source: Blackman-Harris, 1.5
  pixels wide, sampled by filter importance sampling, so every sample
  weighs the same.
- `sampler.h`: the sampler every device draws its samples from, OpenQMC's
  `PmjBnSampler`, behind one alias. Each device initializes its cache
  once, in its own memory.
- `light_shapes.h`: the shapes of the lights that rays meet (sphere, rect,
  disk and cylinder), in the light's own space: their bounds, and where a
  ray first meets them, its point, vector and normal typed by that space.
  CPU and GPU devices intersect them with the same code.
- `film.h`: the film every device renders a product into, single-source.
  `PlanFilm` lays out its count plane, each pixel's samples, then one
  float32 plane per render var, at most `kMaxFilmPlanes`, each as its var's
  render buffer, into a `FilmLayout` of fixed capacity, which a GPU reads as
  plain data. `PixelIndex` finds a pixel in a plane and its render buffer.
  Each var's plane holds the running mean of the device's samples:
  `UpdateMean` takes the mean of a batch of passes into it, weighted by the
  batch's samples, and `AccumulatePixel` does so for a pixel in each plane.
  `PlaceholderPixel`, a template over the device's trace of a camera ray, is
  the placeholder integrator's pixel over a `PassBatch`: the mean over the
  batch's samples, pass s drawing sample s, of the base color of the first
  hit, black where a ray meets nothing, as the color, with alpha 1, and as
  the albedo, the depth of the first hit, +∞ where a ray meets nothing, and
  its geometric normal.
- `base_color.h`: `BaseColorOf`, the base color of a material network, its
  surface's color input times its weight, which the devices resolve for
  each material at each commit and the placeholder integrator gives each
  hit; the fallback material's 18% gray when it has no single value.
- `single_source_check.cu`, in `src/device/`, calls the single-source
  functions from a kernel, for nvcc to compile them whenever the GPU module
  builds; nothing runs it. What marks them is core's `single_source.h`.
- `change_set_check.h`: `ChangeSetCheck`, which the render delegate's
  committer runs on each change set, before any device commits it, when the
  device component logs at debug level. It checks the change set against
  what the change sets before it gave: ids in range, an id removed or
  updated held and an id added free, an update carrying only the members
  its change flags name, cross-references that resolve, sizes and
  alignment. It logs what it checked as the `device` component, at debug
  level, with a digest of what it holds that does not depend on the ids,
  which it computes by walking each prim's member lists.

Private headers (`src/device/`), the parts of the change set check:
`check_state.h`, the record it holds of each prim from the change sets
before; `check_prototype.h`, the rules a prototype's content keeps, and
`check_replaced_prims.h`, those of the kinds replaced whole, a material
network, a light, a camera and a texture; `check_result.h`, what a rule
gives; `check_digest.h`, the digest of a prim.
