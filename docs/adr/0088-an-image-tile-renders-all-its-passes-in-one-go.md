# An image tile renders all its passes in one go

Superseded by four decisions. This record decided five things under a title
that names the first, and each of the four holds a part of it:

- docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md: an image
  tile goes through all its passes in one go, the devices take zones of image
  tiles, the image tile order, the step of 16 passes, a lost zone, and a GPU.
- docs/adr/0095-path-guiding-learns-before-the-image-renders.md: path guiding
  and its learning phase.
- docs/adr/0096-a-run-uses-one-kind-of-device.md: a run uses CPU devices or GPU
  devices, and never both.
- docs/adr/0097-adaptive-sampling-is-decided-by-the-holder-of-a-zone.md: the
  holder of a zone decides where its pixels stop.

This decision revises five others:

- docs/adr/0004-render-devices.md. A render uses CPU devices or GPU devices, and
  never both. It uses CPU devices unless told otherwise.
- docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md. The
  devices share the image of a product, and no longer its passes. Their
  counter counts image tiles.
- docs/adr/0044-adaptive-sampling-decides-at-pass-boundaries.md. The device
  that renders a part of the image decides where it has converged. The
  coordinator computes no mask.
- docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md. A
  thread of a CPU device keeps its image tile for all of its passes,
  and not for those of a batch of 100 ms.
- docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md.
  Its limits hold between devices of one kind that differ in speed, and count
  image tiles where they counted passes.

Everything that this decision decides is built, on CPU and on GPU devices,
except adaptive sampling (#233). That includes the choice of one kind of device for
each run, the zones of image tiles that every device takes, the image tile
order, and path guiding (#1417), with its learning phase and its small image on
the display.

Two words are kept apart here. An **image tile** is a square of pixels that a
CPU thread renders. A **texture tile** is a block of texels that a texture
cache reads from a file.

## Why

The textures of a film scene do not fit in memory. A device keeps the texture
tiles it used last in a cache, and reads the others from files. Those reads
are what umbra wants fewest of.

Under ADR 0021, a device renders a few passes of the whole image, then a few
more. Every time it goes over the image, it needs the texture tiles of the
whole image again. A cache smaller than those has dropped them since.

A thread that renders every pass of an image tile before it moves on needs the
texture tiles of that image tile once. The next image tile lies beside it, and
shares many of them.

A prototype counted the reads (#1406). It rendered two scenes at 3840 × 1608 and
64 passes, on 64 threads, and replayed their texture requests through simulated
caches:

- **a landscape**, the Moana Island Scene. Most rays that bounce leave for the
  sky. The frame touches 181 MB of texture tiles;
- **an interior**, Netflix Animation Studios ALab, with its 4K textures. Rays
  bounce from wall to wall. The frame touches 2.4 GB.

These are the texture tiles read, in thousands, by the size of the cache. A
**sweep** goes once over the image, and gives each image tile several passes before
the next one. The two sweeps here are one of 16 passes and one of 48, of image tiles
of 16 × 16 pixels:

| Landscape | 8 MB | 64 MB | 128 MB | 256 MB |
| --- | ---: | ---: | ---: | ---: |
| ADR 0021, batches of 1 pass | 13,759 | 7,607 | 1,481 | 304 |
| ADR 0021, batches of 4 passes | 7,117 | 3,592 | 1,798 | 304 |
| Two sweeps, row by row | 1,517 | 594 | 541 | 304 |
| **Two sweeps, Hilbert order** | 1,479 | **668** | 528 | 304 |
| Two sweeps, spiral | 1,909 | 710 | 533 | 304 |

| Interior | 8 MB | 64 MB | 256 MB | 1 GB |
| --- | ---: | ---: | ---: | ---: |
| ADR 0021, batches of 1 pass | 1,707,852 | 520,335 | 89,378 | 6,972 |
| ADR 0021, batches of 4 passes | 1,685,634 | 421,873 | 62,999 | 1,990 |
| Two sweeps, row by row | 1,414,727 | 229,122 | 7,997 | 260 |
| **Two sweeps, Hilbert order** | 1,274,403 | 172,791 | **2,652** | 273 |
| Two sweeps, spiral | 1,474,617 | 250,540 | 10,184 | 262 |

- **Two sweeps read less in both scenes**, wherever the cache does not hold the
  whole frame. Against batches of one pass, Hilbert order reads 11 times less in
  the landscape with 64 MB. In the interior it reads 3 times less with 64 MB, and
  34 times less with 256 MB.
- **One sweep reads less still in the landscape**, 1.8 times less than two with
  64 MB, and as much in the interior. That is what this decision takes.
- **An interior needs a larger cache.** With 64 MB, 98% of its reads come from
  hits after a bounce, which land anywhere in the room. The order of the image
  tiles gathers the rays of the camera, and helps those little.
- **The gain grows with the passes.** The landscape at 256 passes and 64 MB reads
  29,983 thousand in batches of one pass, and 632 thousand in two sweeps row by
  row: 47 times less.
- **A cache that holds the whole frame makes the order irrelevant.**

The prototype gives every surface a gray that sends back half of the light, since
umbra does not read textures yet. It leaves out the fur and the cloth of the
interior, which are curves.

## The decision

### An image tile goes from pass 0 to its last

A thread takes an image tile, and renders its passes from 0 until it has converged
or holds all of them. Then it takes the next one. So a product goes over its image
once:

```text
 thread 1   image tile 1: passes 0 ──▶ N       image tile 4: 0 ──▶ 32, converged   ...
 thread 2   image tile 2: 0 ──▶ 48, converged   image tile 3: 0 ──▶ N              ...
```

Nothing waits for the whole image before the end of the product. The number of
passes is free.

### Path guiding learns before the image renders

A bounce picks its direction from the material alone, and rarely finds light
that comes through a small window. **Path guiding** learns from where light
reaches each part of the scene, and sends more bounces that way (#1417). What it
learns is the **field**: the scene split into regions, each with the directions
that light comes from. Open PGL computes it.

Each frame starts with a **learning phase**. It renders a small image of the same
scene through the same camera, and keeps the samples of its bounces:

```text
 learning phase (960 × 540)                               image (3840 × 2160)
 trace ─▶ train ─▶ trace ─▶ train ─▶ … ─▶ field ─▶    passes 0 to N, guided
 └─ round 1 ────┘  └─ round 2 ────┘  rounds 3 and 4
```

- **The coordinator's own render node traces**, the one that `umbra render` starts
  on its machine. Each bounce gives a sample: its position, its direction, the light
  that came from there, the density of the direction, and the distance.
- **The coordinator trains the field** from those samples. It needs no scene for
  that, so docs/adr/0035-only-the-render-node-renders.md stands.
- **Round 1 is not guided. Each round after it is guided by the field of the
  rounds before**, so it finds more of the light that is hard to find.
- **The field reaches a little past its samples.** Its box is the box of round
  1's samples, grown on every side by 1% of its diagonal. A sample lies a hair
  off its surface, and a bounce asks the field at the surface itself. Without
  the margin, the walls, the floor and the ceiling of a room, which bound the
  samples, fall outside the field and are not guided.
- **The field does not change during the frame.** The coordinator sends it to
  every render node, also to one that joins later. Every pass is guided, the first
  ones too.
- **A small image is enough**, since the field describes regions of the scene, and
  not pixels. It has 1 pixel in 16, and each round traces it 4 times, in 4
  rounds. At 4K, the phase takes 2 to 4 s, the time of 3 to 6 guided passes of
  the full image.
- **These numbers are fixed**, and not a share of the frame's passes. The phase
  holds every render node of the frame, so a share would cost more the more
  render nodes a frame has. And the field learns most of what it can from few
  samples.
- **The display shows the small image, enlarged, until the image tiles arrive.** So
  the whole frame is seen early. The small image goes nowhere else: not into the film,
  the checkpoint or a file.
- **It looks through every different camera of the frame's products**, with a small
  image for each. One field learns from all of them, since it describes the scene.
  Otherwise a second camera that looks elsewhere would have more noise.
- **A stage can turn guiding off**, with `umbra:pathGuiding` on its render settings.
  Guiding is on when that is not authored, on CPU and GPU devices alike. A
  scene of direct light gains little from it, and pays for it at each bounce.
- **A run on GPU devices was unguided when the stage did not author
  `umbra:pathGuiding`**, until #1465 made a guided pass cheaper on GPUs. A
  guided pass cost 5.06 times an unguided one there, so a guided render had
  more noise at equal time (see the measures below). The frame's report and its
  stats gave the reason. Since #1465, an unauthored stage is guided on GPU
  devices too, and that reason is gone.
- **Guiding is on for every render node of a frame, or for none.** Otherwise the
  noise would change from zone to zone.
- **With `none,cpu` or `none,gpu`, a run has no guiding.** The coordinator has no
  render node of its own then. The run warns once, says how to turn guiding on, and
  renders without it.
- **CPU and GPU devices read the same field.** The CPU trains it, and each device
  holds a copy in its own memory. A run on GPUs learns on the GPUs of the
  coordinator's own render node. The devices share the code that reads the field
  and the math of a light sample, so a guided image has the same mean on either
  kind. Training stays on the CPU.
- **A failed learning phase ends the run with an error.** It fails
  when the own render node is lost before the field is trained, when none of its
  devices has room for the frame, or when Open PGL refuses or fails to train, in
  any round. The frame does
  not fall back to rendering unguided: a frame of a shot that renders unguided
  has other noise than its neighbors, which a viewer sees as flicker. The
  checkpoints of the frames before stay, so the run resumes at that frame.
- **A suspend or a cancel during a learning phase is no failure.** The phase
  stops, and the run suspends or cancels as it does in the middle of a frame.
  Nothing of the phase goes into a checkpoint: a resumed frame learns again.
- **Samples that carry no light render the frame unguided**, with a warning. There
  is nothing to guide toward, as in a scene with no light. The coordinator
  decides it from the samples themselves: none carries light. A later round whose
  samples carry no light teaches nothing, and the field of the rounds before
  stays.

A field that learned badly gives more noise, and never a wrong image: each bounce
is divided by the density it was drawn with.

### The devices take image tiles from one counter

- The image tiles of a product are numbered along a path through the image, the
  image tile order below. The counter holds the next number that no device has
  taken.
- A device takes a **zone**: consecutive image tiles, which are neighbors in the
  image. So the textures of a device's cache are those of its part of the image.
- The coordinator hands out zones to the render nodes as it handed out blocks of
  passes, sized by each render node's rate
  (docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md). The devices of
  a render node take smaller zones from them.
- The limits of ADR 0078 size a zone, with the time of an image tile in place of
  the time of a pass.
- **At the end of a product, idle threads split the image tiles that are left**
  into blocks of 8 × 8 pixels. The split is by pixels, and never by passes, so
  the passes of a pixel are always rendered in order.

A zone has one holder at a time. So the passes a pixel holds are always the
first ones, `[0, n)`, and its count of samples says which
(docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md). A film needs
no list of the passes it holds.

### The image tile order is a setting

The numbers follow one of three paths. Code names them by an enum,
`ImageTileOrder`, and a stage chooses one by the render setting
`umbra:imageTileOrder`:

| Value | Enumerator | The path | For |
| --- | --- | --- | --- |
| `hilbert`, the default | `kHilbert` | a Hilbert curve, which stays close to where it was | the fewest reads in most scenes |
| `scanline` | `kScanline` | row after row, from the top | a landscape, whose textures lie in bands |
| `spiral` | `kSpiral` | from the center outwards | seeing the middle of the image first |

```text
 hilbert             scanline            spiral
  1  2 15 16          1  2  3  4          7  8  9 10
  4  3 14 13          5  6  7  8          6  1  2 11
  5  8  9 12          9 10 11 12          5  4  3 12
  6  7 10 11         13 14 15 16         16 15 14 13
```

- One function numbers the image tiles for each value. Nothing else depends on
  the order, so another one is a value and a function.
- The coordinator reads the setting, and numbers the image tiles for every render
  node.
- **The order does not change the image**, up to rounding. It changes the reads,
  and which part of the image clears first.

### A render uses one kind of device

Each pixel comes from one device. If a CPU and a GPU shared a
frame, their zones would meet in it. The two do not trace alike: Embree and OptiX
may find the edge of a curve in slightly different places, and each kind may read a
texture in its own way. Under ADR 0021 every pixel mixed the passes of both, which
hid such a difference. Here it would show as a seam. So:

- **A render uses CPU devices or GPU devices, and never both.** All the devices of
  that kind share each frame, on every render node.
- **CPU devices are the default.** They render any scene. A render uses GPU devices
  when it is asked to, so its look does not depend on which machines are free.
- **The kind holds for the whole run**, and not for one frame. Frames that took
  turns between the kinds could flicker. A resumed run keeps the kind it had.
- **`--devices` chooses the kind**, and always says it:

  | Value | The machine's own devices that render |
  | --- | --- |
  | `all,cpu`, the default, or `all,gpu` | every one of that kind |
  | `cpu0,cpu1` or `gpu0,gpu3` | those named, all of one kind |
  | `none,cpu` or `none,gpu` | none: only render nodes that join the cluster render, on that kind |

- **A render node has one kind too.** `umbra join` reads `--devices` in the same way,
  and takes `all,cpu` by default. A machine that offers both its CPUs and its GPUs
  to a cluster runs two render nodes, one with `--devices=all,cpu` and one with
  `--devices=all,gpu`.
- **The coordinator tells the kind to each render node that joins.** A render node of
  the other kind takes no part in the run, and says so. It does not open the scene,
  so it holds little memory while it waits for the next run.

```text
 run 1, on GPUs   each frame:  zones ──▶ gpu0 and gpu1 of node A, gpu0 of node B
 run 2, on CPUs   each frame:  zones ──▶ cpu0 of node C, cpu0 and cpu1 of node D
```

A GPU speeds up a farm by rendering whole runs. A feature may come to one kind of
device first, such as path guiding (#1417). Both kinds still aim at the same light,
and their images match within noise, as ADR 0071 asks.

### A step of 16 passes

A thread renders an image tile in steps of 16 passes. The sampler's samples are
spread evenly in each group of 16. A step ends at a multiple of 16, or at the
last pass. After a step, a thread may do three things, and it then goes on with
the same image tile:

- it stops the pixels that have converged, as below;
- it pauses while the device copies its film, for a partial film, the display
  or the checkpoint;
- it gives its image tile back, when the run suspends.

So a film may hold image tiles that are not finished. A thread that waits for
the others waits for one step at most.

### The holder of a zone decides where it stops

ADR 0044 gave the decision to the coordinator because a device held a part of
the samples of each pixel, and which part changed from run to run. The holder of
a zone renders all of them, in order. So it decides alone, and
two runs still stop the same pixels at the same passes, up to rounding:

- **The error is measured in each pixel, and decided for each block of 8 × 8.**
  A few samples may miss a small light, and call a noisy pixel converged. Its
  neighbors make that less likely. A block stops once all of its pixels have
  converged.
- **It is decided at multiples of 16 passes**, from a minimum of passes on.
- **A block that has not converged goes on to `samplesPerPixel`.** umbra does not
  give up early on a pixel that would not converge by then.
- A wave takes the pixels of the blocks still going, and fills itself with the
  next passes of the same step.
- **A zone whose pixels hold passes already comes with their estimates**, as after a
  resume or the loss of a render node. The estimates are the numbers that the criterion reads. The device keeps them apart from its
  film, which starts again from zero after each hand-over.

Nothing waits for the whole image. Under ADR 0044 each decision point was a
barrier for every device, at 16, 32, 64… passes. Here there is none.

Issue #233 settles the criterion, its threshold and its minimum of passes.

### A lost zone, and a checkpoint

- When a render node or a GPU is lost, its zones go to another of the same kind.
  The coordinator's film says how many passes each pixel holds, and the new holder
  goes on from there.
- A checkpoint holds the counts of samples per pixel, as it does now. A resumed
  run hands out the image tiles that are not finished. It decides again whether a
  block has converged, from the same estimates.
- A run may stop every pixel at a given pass, and another may go on from it
  (#1416). Each such stop goes over the image once more.

### A GPU

A GPU holds each texture whole in its memory, so the order costs it no reads. It
takes larger zones, and fills its wave with the image tiles and the passes of a
step. It decides where blocks stop after each step, as a CPU does.

A scene whose textures do not fit in the GPU's memory renders on CPU devices. The
4K textures of the interior above take 640 GB. #1202 is to load a GPU's texture
tiles on demand.

## Considered options

- **Batches of 4 passes over the whole image.** With 64 MB, they read 2.1 times less
  than batches of one in the landscape, and 1.2 times less in the interior.
- **Two sweeps: a short one of 16 passes over the whole image, then a long one for
  the rest.** This record first chose it. The whole image is seen early, at full
  size, on every kind of run. But the long sweep waits until the short one has folded,
  and its zones carry the estimates of the first passes. In the landscape, the short
  sweep costs 1.8 times the reads of a single sweep with 64 MB. In the interior it
  costs nothing there. Path guiding was to learn from it, and no longer needs it.
- **Path guiding that learns from the image itself**, at pass 16, or at 16 and 64.
  The passes before the first training would not be guided, and each training after
  it would go over the image once more, and wait for the whole of it.
- **A field for each render node, trained on its own samples.** The field would
  depend on which image tiles each one got, so two runs would not match.
- **A learning phase that all the render nodes share.** The others would wait less.
  But the samples would cross the network, and have to be put in order. On 3 equal
  render nodes, the wait is about 0.15% of a render of 1024 passes, by estimate and
  without the training itself.
- **A learning phase that is a share of the frame's passes**, 1% or 2% of them.
  A frame of 1024 passes would learn on 10 to 20 passes of the full image, 10
  to 20 times what it learns on now. In the room, that takes 40 to 80 s: 5% to
  10% of the render on one render node, and a third to a half of it on 10,
  which all wait. It lowers the noise of a pass by 2% more. Traced as more
  passes a round, its samples hold 6 to 12 GiB on the coordinator node.
- **A render node started for the learning phase alone, under `none`.** It would
  open the scene once more, on a machine that was asked not to render.
- **More sweeps**, with stops at 16, 64 and 256 passes or at 16, 32, 64 and 128.
  In the landscape, they read 2.5 and 4 times as much as one sweep, with image
  tiles of 32 × 32 in Hilbert order at 64 MB. Once each zone decides for itself,
  adaptive sampling needs none of them.
- **Rows as the default.** In the landscape, rows read 11% less than Hilbert order
  with 64 MB. In the interior they read 33% more with 64 MB, and 3 times more with
  256 MB. With texture tiles of 64 KiB and a cache of 64 MB, Hilbert order reads
  less in both scenes.
- **Morton order**, a path of nested squares with jumps between them. It reads up
  to 10% more than Hilbert order in the interior, and at most 2% less in the
  landscape.
- **Rows in alternate directions.** They read as many texture tiles as rows in the
  landscape, or a little fewer, and 7 to 25% fewer in the interior from 64 MB to
  256 MB. Hilbert order gains more there.
- **An order by texture.** A short sweep tells which texture tiles each image
  tile asks for, and a long one follows image tiles that share them. It reads
  8% more than Hilbert order in the interior with 64 MB, and 40% more with 256 MB.
- **CPU and GPU devices in one frame, each with its zones.** Both kinds would have
  to give the same mean and the same noise, in every feature, forever. Any
  difference left would show as a seam.
- **CPU and GPU devices in one frame, each with its passes.** Every pixel would take
  the same share of its passes from each kind, so no seam would show. But each kind
  reads the textures of the whole image, and adaptive sampling waits for both at
  every decision. That is much work for the little a CPU adds to a GPU.
- **CPU and GPU devices in one frame, as RenderMan XPU does** (Christensen et al.,
  "RenderMan XPU: A Hybrid CPU+GPU Renderer for Interactive and Final-frame
  Rendering", HPG 2025). Its images are a mix of pixels from both kinds, and a CPU
  image differs from a GPU one by 0.27% (root mean square) in the scene they
  compare. That rests on a ray tracer of its own, in C++ and CUDA. Its authors
  tried OptiX, and saw curves look different from their own code's. umbra traces
  with Embree and OptiX, and would have to write and keep such a ray tracer, without
  the GPU's ray tracing hardware. The gain depends on the scene:

  | Scene of the paper | GPU alone | CPU and GPU | Longer without the CPU |
  | --- | ---: | ---: | ---: |
  | A toy character, the alien | 17 s | 17 s | 0% |
  | Hair | 31 s | 26 s | 19% |
  | A furnished room, 1024 samples per pixel | 768 s | 615 s | 25% |
  | A cloud | 146 s | 81 s | 80% |

  The paper does not say how it shares out the passes of a pixel, nor whether
  several machines render one frame. If both kinds came to give the same image in
  umbra, this choice could be looked at again.
- **Several devices of one kind for each image tile.** Every decision to stop would
  wait for all of them, and each CPU node would read the same textures.
- **Larger waves, with their hits sorted.** Waves of 262 thousand paths, in image
  tiles of 128 × 128, read 3.3 times less than Hilbert order with 16 × 16 in the
  interior with 64 MB, and 2.8 times more with 256 MB. In the landscape they read
  1.5 times more with 64 MB. They pay only where the cache is a small part of what
  the frame touches. The wave of ADR 0071 stays, and #1204 takes up the sort once
  devices read textures.
- **Larger image tiles.** With 32 × 32 pixels, the two sweeps in Hilbert order read
  2.4 times more in the landscape with 8 MB, and 2.7 times more in the interior
  with 256 MB. Small image tiles also end a product sooner.
- **Deciding for each pixel alone.** It stops more pixels, and leaves the ones
  whose few samples all missed the light.

## Consequences

- **A display fills along the image tile order**, with image tiles that are nearly
  final, and no longer clears everywhere at once. A mistake in a corner may show
  late. The small image of the learning phase shows the frame before that. A run
  without guiding has none, such as one with `none`. The order `spiral` starts at
  the middle.
- **Image tiles do not cost the same**, as passes did. Sky is fast, and foliage
  is slow. The time of an image tile is a rougher guess than the time of a pass,
  so zones get smaller towards the end of a product.
- **The other render nodes wait for the learning phase** at the start of each frame.
- **A run with `none` has more noise than one without**, when guiding is on. The mean
  is the same.
- **Two runs on one machine match up to rounding**, when both are guided or neither
  is. Open PGL trains the same field from the same samples, whatever their order
  and the number of threads: #1417 tested it. A difference in rounding moves the
  samples of paths that pass close to a light, and the field moves with them. The
  pixels whose light is steep in the field's lobes move more. So two processors of
  different models may learn slightly different fields, and the noise of their
  images then differs, while the mean is the same.
- A guided run may resume with `none,cpu`. The rest of its frame is then not
  guided.
- **Guiding paid in few scenes, at equal time, as it was first built.** #1448
  measured it on a CPU of 32 cores, at 4K, against `umbra:pathGuiding = false`:

  | scene                         | noise of a pass | time of a pass | noise at equal time, 64 / 256 / 1024 passes |
  | ----------------------------- | --------------- | -------------- | ------------------------------------------- |
  | the sunlit room of examples/  | 11% less        | 1.90 times     | 83% / 72% / 69% more                        |
  | ALab                          | 10% less        | 1.07 times     | the same / 3% less / 3% less                |
  | the Moana Island Scene, sunlit | 11% more       | 1.01 times     | 17% / 14% / 13% more                        |

  A guided bounce asks the field at each bounce, and its time is what keeps the
  room from gaining. In the Moana Island Scene, the sun lights almost every
  surface directly, and the bounces that the field takes from the material find
  less.
- **#1460 found where the time and the noise went, and fixed it.** Russian
  roulette judged a guided bounce by a β that the mix's large density makes
  small, and ended most of the paths that the field sent toward the light. The
  reader summed one lobe at a time, and turned every lobe toward the point again
  for each density. The field drew many of its directions into the surface. Now
  roulette judges a guided bounce by its material's own β, a region turns its
  lobes once and sums eight at a time, and a guided bounce draws from the field
  times the cosine. Of these, the roulette leaves a guided pass of the room with
  about 2.6 times less noise, and the cosine with 18% less in the room and 14%
  less in ALab. Measured again on a shared machine, at 4K but for the island
  scene, at 1920 × 804:

  | scene                          | noise of a pass | time of a pass | noise at equal time, 64 / 256 / 1024 passes |
  | ------------------------------ | --------------- | -------------- | ------------------------------------------- |
  | the sunlit room of examples/   | 70% less        | 1.76 times     | 42% / 46% / 47% less                        |
  | ALab                           | 29% less        | 1.10 times     | 19% / 21% / 22% less                        |
  | the island scene, sunlit       | 1% more         | 1.01 times     | 8% / 4% / 3% more                           |

  So guiding is on unless a stage turns it off.
- **The island scene loses with guiding, a known limitation.** It has 8% more
  noise at 64 passes, and 3% more at 1024. Its sun lights almost every surface
  directly, so the field finds little that the material and the light's own
  samples do not, and each bounce pays for asking it. A stage like it turns
  guiding off with `umbra:pathGuiding = false`.
- **On a GPU, a guided pass costs more, and guiding loses at equal time.** #1449
  measured the sunlit room of examples/ on one RTX 5070 Ti of 16 GB, at 4K and
  64 passes, against `umbra:pathGuiding = false`, beside the CPU's figures of
  #1460:

  | the sunlit room of examples/ | noise of a pass | time of a pass | learning phase | noise at equal time, 64 / 256 / 1024 passes |
  | ---------------------------- | --------------- | -------------- | -------------- | ------------------------------------------- |
  | CPU of 32 cores              | 70% less        | 1.76 times     | 4 s            | 42% / 46% / 47% less                        |
  | GPU                          | 62% less        | 5.06 times     | 3.8 s          | 124% / 99% / 93% more                       |

  An unguided pass takes 67 ms on the GPU, and a guided one 341 ms. The
  learning phase traces its 19.8 million samples on the GPU in 1.9 s, and the
  CPU trains on them in 1.8 s. The guided image has the mean of the unguided
  one and of the CPU's. ALab and the island scene do not fit in the memory of
  that GPU, guided or not, and are not measured on it. So a run on GPU devices
  was unguided unless its stage authored `umbra:pathGuiding = true`, until
  #1465.
- **#1465 found where a guided GPU pass spent its time, and cut it.** A
  region keeps about 900 bytes per thread, which a GPU holds in its local
  memory, its slow main memory, and the compiler put the whole guided BSDF
  there with it. A guided bounce also copied its region twice. Now a bounce
  makes its region where it keeps it, a GPU device reads each lobe from the
  field again at each density instead of keeping the region
  (`include/umbra/render/backend/guiding/streamed_region.h`), and a density
  times the cosine takes one exponential. The shading stages hold 512 and 128
  bytes of local memory per thread, from 3,136 and 2,824. Measured as above,
  against an unguided reference of 8,192 passes:

  | the sunlit room of examples/ | noise of a pass | time of a pass | learning phase | noise at equal time, 64 / 256 / 1024 passes |
  | ---------------------------- | --------------- | -------------- | -------------- | ------------------------------------------- |
  | GPU, before #1465            | 62% less        | 5.06 times     | 3.8 s          | 124% / 99% / 93% more                       |
  | GPU, after #1465             | 65% less        | 2.24 times     | 3.8 s          | 8% more / 14% less / 20% less               |

  An unguided pass takes 69 ms, and a guided one 155 ms. So a run on GPU
  devices is guided unless its stage turns guiding off. The rest of a guided
  pass's cost is the field's lobes, which the product's scale, the draw and
  each density read again, three or four times per bounce.
- **A larger learning phase lowers the noise of a pass a little.** In the room at
  4K, the phase of 4 rounds of 4 passes of 1 pixel in 16 traces 19 million
  samples in 4 s, half of it training. 16 times the samples lower the noise of a
  pass by 2% more, and take a minute and 12 GiB on the coordinator node, which
  holds 60 to 155 bytes for each sample of a round. In a sunlit scene of
  foliage, 4 times the samples lower it by 2% more. In ALab at 4K, 2 rounds
  lower it by 6% and take 1 s, 4 rounds by 10% in 2 s, and 8 rounds by 13% in
  4 s. At equal time, 4 rounds instead of 2 give ALab 3% to 4% less noise from
  64 to 1024 passes, and the room 2% more at 64 passes and 2% less at 1024; 8
  rounds instead of 4 give the room 5% more noise at 64 passes and 1% less at
  1024, and give ALab the same noise at 64 passes and 4% less at 1024.
- The ledger, the counter, the feed of a render node, the batch and the protocol
  count image tiles. The pass ranges of a film and of the protocol go.
- **The CPU of a machine with a GPU no longer helps a render on GPUs.** ADR 0078
  measured what it added at 1080p and 256 passes: the GPU alone takes 14% longer on
  the plane, and 7% longer on the cloud.
- **A machine without a GPU cannot speed up a render on GPUs.** It takes other runs,
  which the farm manager hands out
  (docs/adr/0054-penumbra-is-umbras-render-farm-manager.md).
- A render without `--devices` used the GPUs, and no longer does. A run on CPUs
  that leaves a GPU idle ends with the `idle-gpu` hint.
- The `device-share` hint of ADR 0071 goes. Its threshold came from a CPU that
  rendered beside a GPU, and nothing measures one for devices of one kind.
- An image is the same up to rounding from run to run on one kind of device.
- The figures are of two scenes, and count reads, not time. The size of the image
  tile and the default order are tuned again once devices read textures.
