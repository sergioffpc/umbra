# device

The `device` module holds what a device builds its render data from, and the
interface every device implements
(`docs/adr/0013-devices-render-from-their-own-memory.md`). It holds no
OpenUSD type and owns no host copy. The render delegate, `umbra::delegate`,
converts what its prims sync into host copies. At each commit, the render
delegate hands every device views of them.

The devices implement the interface in modules of their own. Each depends on
`device`, never the reverse:

- the CPU device is `umbra::device::cpu` (`src/device/cpu/`);
- the GPU device is `umbra::device::gpu` (`src/device/gpu/`).

The module holds what every device runs on, not what a device renders. The
rendering algorithms that both kinds of device run are single-source. They
live in modules of their own, between `device` and the devices' backends
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).
Each of them depends on `device`, never the reverse:

- `sampling`: the sampler;
- `camera`: the camera rays;
- `film`: the pixel filter, and the accumulation of a pixel's samples;
- `light`: the lights, and how they are sampled;
- `material`: the base color of a material network, and its BSDF;
- `integrator`: the light of a path, which draws on all of the others.

Of the film, `device` keeps the layout and the running mean (`film_layout.h`).
The host's merge, the render node and the coordinator node read them too.

The module's points, vectors, directions, normals, boxes and transforms are
`umbra::math`'s, typed by their coordinate space
(`docs/adr/0063-points-vectors-and-transforms-carry-their-space.md`,
`docs/adr/0067-the-rest-of-imath-carries-its-space.md`). Its colors are its
own `Color` (`color.h`). The single-source code compiles these types for the
GPU too. Where the code crosses to a device's own layout, such as OptiX's
`float3`, it converts to that layout.

Public headers (`include/umbra/device/`):

- `render_data.h`: the views of what a device builds its render data from.
  They hold prototypes with their instances, lights, cameras, material
  networks and textures. A dense id per kind names each prim. The header owns
  the units and conventions of render data:
  - Each attribute is one array, and every numeric array is aligned to
    16 bytes.
  - Points are `Float3`: an object-space point of `umbra::math`, padded to a
    16-byte stride. Each motion sample has one array of points.
  - Transforms are `umbra::math`'s, in double, for row vectors. Each is typed
    from the object's, the light's or the camera's space to world space.
  - Each struct lists its members beside its definition.

  `render_data.h` includes the views of each kind from a header of its own:
  - `prim_id.h`: the dense id of each kind of prim, and `PrimId`, any of
    them.
  - `color.h`: a color in ACEScg, with or without an alpha.
  - `colorimetry.h`: light in CIE XYZ, which the film holds, and the
    conversions between CIE XYZ and ACEScg.
  - `primvar.h`: a primvar, and the rates its values map at: per point, per
    face, per corner or for the whole mesh.
  - `instance.h`: an instance, a placement of a prototype or of a light.
    Its transforms are typed from the object's or the light's space to world
    space.
  - `emission.h`: the light a mesh's surface emits, and whether an emission
    is normalized by its light's size.
  - `prototype.h`: a prototype, a triangle mesh with its instances, its
    `Float3` points and its triangles.
  - `texture.h`: a texture, a file with the color space of its texels.
  - `material_network.h`: a material network, with its nodes, parameters and
    connections.
  - `light.h`: a light, its six shapes, the portal, and its IES profile.
  - `camera.h`: a camera and its projection.
- `change_set.h`: the change set of a commit. It lists the prims added,
  updated and removed, by id. An updated prototype carries change flags.
  `kPrototypeMemberChanges` gives the flags of each member of a prototype.
  The change set check reads them to apply an update in part.
- `members.h`: member lists. Each struct of `render_data.h` and
  `change_set.h` names its members once, as `Members`. The walks that visit
  every member use the list: the wire's encoder and decoder, and the change
  set check's digest. A list binds its struct with a structured binding. A
  member added to the struct and not to its list fails to compile. Each walk
  also checks, at compile time, that the list hands on every member it binds
  (`ListsEveryMember`).
- `device.h`: the `Device` interface. A device commits a change set into its
  own memory, and renders a render product from it. A commit that runs out
  of memory fails with `kResourceExhausted`. The device then sits out the
  rest of the run. `Device::last_commit` gives the figures a device counted
  of its last commit.
- `device_kind.h`: `DeviceKind`, the two kinds of device, a NUMA node's
  cores and a GPU. `DeviceKindName` names a kind, `cpu` or `gpu`, as the
  reports write it. `DeviceName` names every device: `cpu<node>` and
  `gpu<ordinal>`.

  The header is apart from `device.h`, so that the protocol and the
  coordinator node include the kinds without the `Device` interface. A
  coordinator node has no devices.
- `frame_parameters.h`: the frame parameters a device receives for each
  render product, besides render data. They hold:
  - the frame's number in the run, which draws its samples;
  - the shutter, the camera and the image;
  - the samples per pixel and the render vars to fill;
  - when the device copies its device film to the host.

  The header is apart from `device.h`, so that the GPU module's ABI includes
  it without the `Device` interface.
- `product_passes.h`: where a frame's render products take their passes when
  another machine hands the passes out, as on a render node.
  `ProductPasses` gives each product's feed of passes, and receives its
  device films. `PartialFilms` merges the device films that a render node's
  devices hand over into the render node's partial films. Each device hands
  its film over by swap and zero.
- `pass_counter.h`: `PassCounter`, the counter every device takes a
  product's sample passes from, in batches. A sample pass is one sample of
  every pixel of the data window. The last batch stops at the samples per
  pixel.
  - `PassCounter::ForEachBatch` is the loop every device takes its batches
    with. It times each batch and sizes the next one from that time. It
    counts each batch in the product's progress phase and in the device's
    `BatchLog`.
  - The counter takes no lock. A device that finds every pass taken is done.
  - `Stop` ends the product early, as a device's failure does.
  - A `PassFeed` can stand between the counter and the devices. A counter
    made over a feed hands out the feed's passes instead of its own. A
    render node feeds its devices the blocks of passes it receives this way
    (`include/umbra/contract/pass/blocks.h`).
  - A counter made from the passes a checkpoint holds hands out only the
    other passes.
  - Before a feed waits for passes, the device hands its device film over
    (`FeedIdle`, `FilmHandOff::BeforeWait`). On a render node, the passes
    the device rendered then leave while it waits.
- `pass_ranges.h`: `PassRanges`, the passes a film holds, as sorted,
  disjoint ranges. A checkpoint keeps them with each film.
- `batch_size.h`: `BatchSize`, how many passes a device's next batch takes.
  A batch lasts about `kBatchTarget`, 100 ms. The first batch is one pass.
  Each later batch is the target over the device's time per pass, smoothed
  over its batches. A batch takes no more than the device's share of the
  passes left while other devices take from them
  (`docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md`).
- `batch_log.h`: `BatchLog`, a device's record of the batches it renders of
  a product. It records each batch's first pass, passes and time, for the
  trace that the render pass writes after the render. It also sums their
  counts and times, and the samples the device dropped as not finite, for
  the frame's figures.
- `host_film.h`: the device film in host memory, `HostFilm`, and the merge
  of device films
  (`docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md`,
  `docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md`).
  - A device hands its device film, with the ranges of passes it holds, to a
    `HostFilm` through a `FilmHandOff`. It does so after its last batch. It
    also does so after a batch when a render node's partial film raises a
    `CopyRequest`.
  - `TakeFilms` merges the device films, in the devices' order, into the
    render buffers and a count plane. Each pixel is the mean of the films'
    means, weighted by their counts of the pixel. Each plane folds as its
    fold kind says (`FoldPixels`). The ranges of the passes merge too.
  - `MergeFilm` merges one film into render buffers that already hold a
    merge of others. It is the step that `TakeFilms` repeats.
  - On a render node, a `FilmSchedule` in the frame parameters makes the
    hand-off swap and zero. When a partial film is due, the device hands its
    device film over and restarts it at zero passes. `HostFilm::Add` adds
    each hand-over to what the host holds. `TakeFilms` empties it as it
    merges it.
- `device_threads.h`: `OnEachDevice`, which has every device commit or
  render at the same time, each on a host thread of its own. Once every
  device has finished, it reports the first failure in the devices' order.
  The render delegate drives a render node's devices with it.
- `commit_figures.h`: `CommitFigures`, what a device counts of its own
  commit (`docs/adr/0023-phases-are-timed-and-reported.md`). It counts the
  bytes its allocations hold after the commit, and the bytes it copied. It
  counts the BLASes it kept, refitted and rebuilt, and its TLAS's instances.
  It times each part. The figures are plain data, and cross the GPU module's
  ABI as they are.
- `id_table.h`: header-only, for the GPU module too.
  - `IdTable` holds the prims of one kind that a device holds, by id. Each
    prim stays at one address until its id is removed.
  - `ApplyIds` is how every device applies the ids of a change set to an
    `IdTable`. It drops the ids removed. It checks that the table holds each
    id updated, once. It then holds each id added, which must be free, with
    a value made anew for the device to fill. Every id is below the count
    of its kind.
  - `ApplyIds` fails with an `IdError`: the rule broken, an `IdFault`, and
    the id.
- `held_prims.h`: how the CPU and GPU devices word what goes wrong with the
  prims they hold, and find and tabulate them by id.
  - `MessageOf` words an `IdError` as the prim's kind, its id and the rule
    it breaks ("prototype 7 is updated twice").
  - `ApplyKindIds` applies a kind's ids with that message.
  - `HeldIn` finds a held prim, or says it is not held.
  - `ValuesById` lays out a value per id, such as each light's color. It
    takes a fallback for an id that nothing holds.

  A change set whose ids do not apply fails the CPU and GPU devices with the
  same message. The GPU module builds `held_prims.cc` in.
- `accel_update.h`: `PlanAccelUpdate`, how every device decides, at an
  update, to keep, refit or rebuild a prototype's acceleration structure,
  and why. It rebuilds the structure in four cases:
  - the topology changes;
  - the structure was built for tracing alone;
  - the number of motion samples or of points changes;
  - the structure was refitted `kMaxRefits` times in a row, 8. Every refit
    loosens its bounds.

  Each device builds, refits and logs in its own way. The GPU module builds
  `accel_update.cc` in.
- `image.h`: the image of a render product. It gives the resolution and the
  data window: the pixels whose centers lie in its dataWindowNDC. It gives
  the quantity each render var holds (color, depth, normal and albedo). It
  says how a camera's aperture conforms to the image.
- `film_layout.h`: the film every device renders a product into, and that
  the host merges. It is single-source.
  - `PlanFilm` lays out the planes into a `FilmLayout` of fixed capacity,
    which a GPU reads as plain data. The count plane, each pixel's samples,
    comes first. One float32 plane per render var follows, as the var's
    render buffer. A film holds at most `kMaxFilmPlanes` planes.
  - `PixelIndex` finds a pixel in a plane and in its render buffer.
  - Each var's plane holds the running mean of the device's samples.
    `UpdateMean` updates it by a batch of passes, weighted by the batch's
    samples. `PassBatch` is such a batch, and `PassCounts` its counts.

  How a device takes its samples into the film is owned by
  `include/umbra/render/backend/pixel/accumulation.h`.
- `change_set_check.h`: `ChangeSetCheck`, which checks each change set
  before any device commits it. The render delegate's committer runs it when
  the `device` component logs at debug level. It checks the change set
  against what the change sets before it gave:
  - ids are in range;
  - an id removed or updated is held, and an id added is free;
  - an update carries only the members its change flags name;
  - cross-references resolve;
  - sizes and alignment are right.

  It logs what it checked as the `device` component, at debug level. The log
  line carries a digest of what the check holds, which does not depend on
  the ids. The check computes the digest by walking each prim's member
  lists.

Private headers (`src/device/`) are the parts of the change set check:

- `check_state.h`: the record the check holds of each prim from the change
  sets before;
- `check_prototype.h`: the rules a prototype's content keeps;
- `check_replaced_prims.h`: the rules of the kinds replaced whole, a
  material network, a light, a camera and a texture;
- `check_result.h`: what a rule gives;
- `check_digest.h`: the digest of a prim.
