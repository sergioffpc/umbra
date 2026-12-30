# Path guiding learns before the image renders

This decision takes path guiding and its learning phase out of
docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md, which decided
them under a title about image tiles. ADR 0088 is superseded, and this record
holds what it said of guiding, with its measures.

Everything that this decision decides is built, on CPU devices and on GPUs
(#1417), with the small image on the display.

## Why

A bounce picks its direction from the material alone, and rarely finds light
that comes through a small window. Most of the paths of such a scene carry no
light, and the image stays noisy for many passes.

The image is rendered once, each image tile through all its passes
(docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md). So nothing
goes over the whole image early, from which the directions of the light could be
learned. And a device that learned from its own zones alone would guide
differently from its neighbor, and from run to run.

## The decision

**Path guiding** learns from where light reaches each part of the scene, and
sends more bounces that way (#1417). What it learns is the **field**: the scene
split into regions, each with the directions that light comes from. Open PGL
computes it.

Each frame starts with a **learning phase**. It renders a small image of the
same scene through the same camera, and keeps the samples of its bounces:

```text
 learning phase (960 × 540)                               image (3840 × 2160)
 trace ─▶ train ─▶ trace ─▶ train ─▶ … ─▶ field ─▶    passes 0 to N, guided
 └─ round 1 ────┘  └─ round 2 ────┘  rounds 3 and 4
```

- **The coordinator node's own render node traces**, the one that `umbra render`
  starts on its machine. Each bounce gives a sample: its position, its
  direction, the light that came from there, the density of the direction, and
  the distance.
- **The coordinator node trains the field** from those samples. It needs no
  scene for that, so docs/adr/0035-only-the-render-node-renders.md stands.
- **Round 1 is not guided. Each round after it is guided by the field of the
  rounds before**, so it finds more of the light that is hard to find.
- **The field reaches a little past its samples.** Its box is the box of round
  1's samples, grown on every side by 1% of its diagonal. A sample lies a hair
  off its surface, and a bounce asks the field at the surface itself. Without
  the margin, the walls, the floor and the ceiling of a room, which bound the
  samples, fall outside the field and are not guided.
- **The field does not change during the frame.** The coordinator node sends it
  to every render node, also to one that joins later. Every pass is guided, the
  first ones too.
- **A small image is enough**, since the field describes regions of the scene,
  and not pixels. It has 1 pixel in 16, and each round traces it 4 times, in 4
  rounds. At 4K, the phase takes 2 to 4 s, the time of 3 to 6 guided passes of
  the full image.
- **These numbers are fixed**, and not a share of the frame's passes. The phase
  holds every render node of the frame, so a share would cost more the more
  render nodes a frame has. And the field learns most of what it can from few
  samples.
- **The display shows the small image, enlarged, until the image tiles arrive.**
  So the whole frame is seen early. The small image goes nowhere else: not into
  the film, the checkpoint or a file.
- **The learning phase looks through every different camera of the frame's
  products**, with a small image for each. One field learns from all of them,
  since it describes the scene. Otherwise a second camera that looks elsewhere
  would have more noise.
- **A stage can turn guiding off**, with `umbra:pathGuiding` on its render
  settings. Guiding is on when that is not authored, on CPU and GPU devices
  alike. A scene of direct light gains little from it, and pays for it at each
  bounce.
- **Guiding is on for every render node of a frame, or for none.** Otherwise the
  noise would change from zone to zone.
- **With `none,cpu` or `none,gpu`, a run has no guiding.** The coordinator node
  has no render node of its own then. The run warns once, says how to turn
  guiding on, and renders without it.
- **CPU and GPU devices read the same field.** The CPU trains it, and each
  device holds a copy in its own memory. A run on GPUs learns on the GPUs of the
  coordinator node's own render node. The devices share the code that reads the
  field and the math of a light sample, so a guided image has the same mean on
  either kind. Training stays on the CPU.
- **A failed learning phase ends the run with an error.** It fails when the own
  render node is lost before the field is trained, when none of its devices has
  room for the frame, or when Open PGL refuses or fails to train, in any round.
  The frame does not fall back to rendering unguided: a frame of a shot that
  renders unguided has other noise than its neighbors, which a viewer sees as
  flicker. The checkpoints of the frames before stay, so the run resumes at that
  frame.
- **A round whose light samples stop coming for 15 s fails the phase**
  (docs/adr/0093-a-suspend-does-not-wait-for-a-render-node-that-hangs.md).
- **A suspend or a cancel during a learning phase is no failure.** The phase
  stops, and the run suspends or cancels as it does in the middle of a frame.
  Nothing of the phase goes into a checkpoint: a resumed frame learns again.
- **Samples that carry no light render the frame unguided**, with a warning.
  There is nothing to guide toward, as in a scene with no light. The coordinator
  node decides it from the samples themselves: none carries light. A later round
  whose samples carry no light teaches nothing, and the field of the rounds
  before stays.

A field that learned badly gives more noise, and never a wrong image: each
bounce is divided by the density it was drawn with.

## Considered options

- **A short sweep of 16 passes over the whole image, to learn from.** ADR 0088
  first chose it. The long sweep after it waits until the short one has folded,
  and the short one costs 1.8 times the reads of a single sweep in a landscape,
  with a texture cache of 64 MB.
- **Path guiding that learns from the image itself**, at pass 16, or at passes
  16 and 64. The passes before the first training would not be guided, and
  each training after it would go over the image once more, and wait for the
  whole of it.
- **A field for each render node, trained on its own samples.** The field would
  depend on which image tiles each one got, so two runs would not match.
- **A learning phase that all the render nodes share.** The others would wait
  less. But the samples would cross the network, and have to be put in order. On
  3 equal render nodes, the wait is about 0.15% of a render of 1024 passes, by
  estimate and without the training itself.
- **A learning phase that is a share of the frame's passes**, 1% or 2% of them.
  A frame of 1024 passes would learn on 10 to 20 passes of the full image, 10 to
  20 times what it learns on now. In the room, that takes 40 to 80 s: 5% to 10%
  of the render on one render node, and a third to a half of it on 10, which all
  wait. It lowers the noise of a pass by 2% more. Traced as more passes per
  round, its samples hold 6 to 12 GiB on the coordinator node.
- **A render node started for the learning phase alone, under `none`.** It would
  open the scene once more, on a machine that was asked not to render.

## Consequences

- **The other render nodes wait for the learning phase** at the start of each
  frame.
- **A run with `none` has more noise than one without**, when guiding is on. The
  mean is the same.
- **The display shows the whole frame early**, as the small image of the
  learning phase. A run without guiding has none, such as one with `none`.
- **Two runs on one machine match up to rounding**, when both are guided or
  neither is. Open PGL trains the same field from the same samples, whatever
  their order and the number of threads: #1417 tested it. A difference in
  rounding moves the samples of paths that pass close to a light, and the field
  moves with them. The pixels whose light is steep in the field's lobes move
  more. So two processors of different models may learn slightly different
  fields, and the noise of their images then differs, while the mean is the
  same.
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
  roulette judged a guided bounce by its β, the share of the light that a path
  still carries. A guided bounce draws its direction from a mix of the field and
  the material, and the mix's large density makes that β small. So roulette and
  ended most of the paths that the field sent toward the light. The reader
  summed one lobe at a time, and turned every lobe toward the point again for
  each density. A lobe is one of the bumps of direction that a region's light is
  made of. The field drew many of its directions into the surface. Now roulette
  judges a guided bounce by its material's own β, a region turns its lobes once
  and sums eight at a time, and a guided bounce draws from the field times the
  cosine. Of these, the roulette leaves a guided pass of the room with about 2.6
  times less noise, and the cosine with 18% less in the room and 14% less in
  ALab. Measured again on a shared machine, at 4K but for the island scene, at
  1920 × 804:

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

  An unguided pass takes 67 ms on the GPU, and a guided one 341 ms. The learning
  phase traces its 19.8 million samples on the GPU in 1.9 s, and the CPU trains
  on them in 1.8 s. The guided image has the mean of the unguided one and of the
  CPU's. ALab and the island scene do not fit in the memory of that GPU, guided
  or not, and are not measured on it. So a run on GPU devices was unguided
  unless its stage authored `umbra:pathGuiding = true`, until #1465.
- **#1465 found where a guided GPU pass spent its time, and cut it.** A region
  keeps about 900 bytes per thread, which a GPU holds in its local memory, its
  slow main memory, and the compiler put the whole guided BSDF there with it. A
  guided bounce also copied its region twice. Now a bounce makes its region
  where it keeps it, a GPU device reads each lobe from the field again at each
  density instead of keeping the region
  (`include/umbra/render/backend/guiding/streamed_region.h`), and a density
  times the cosine takes one exponential. The shading stages hold 512 and 128
  bytes of local memory per thread, from 3,136 and 2,824. Measured as above,
  against an unguided reference of 8,192 passes:

  | the sunlit room of examples/ | noise of a pass | time of a pass | learning phase | noise at equal time, 64 / 256 / 1024 passes |
  | ---------------------------- | --------------- | -------------- | -------------- | ------------------------------------------- |
  | GPU, before #1465            | 62% less        | 5.06 times     | 3.8 s          | 124% / 99% / 93% more                       |
  | GPU, after #1465             | 65% less        | 2.24 times     | 3.8 s          | 8% more / 14% less / 20% less               |

  An unguided pass takes 69 ms, and a guided one 155 ms. So a run on GPU devices
  is guided unless its stage turns guiding off. The rest of a guided pass's cost
  is the field's lobes, which the product's scale, the draw and each density
  read again, three or four times per bounce.
- **A larger learning phase lowers the noise of a pass a little.** In the room
  at 4K, the phase of 4 rounds of 4 passes of 1 pixel in 16 traces 19 million
  samples in 4 s, half of it training. 16 times the samples lower the noise of a
  pass by 2% more, and take a minute and 12 GiB on the coordinator node, which
  holds 60 to 155 bytes for each sample of a round. In a sunlit scene of
  foliage, 4 times the samples lower it by 2% more. In ALab at 4K, 2 rounds
  lower it by 6% and take 1 s, 4 rounds by 10% in 2 s, and 8 rounds by 13% in 4
  s. At equal time, 4 rounds instead of 2 give ALab 3% to 4% less noise from 64
  to 1024 passes, and the room 2% more at 64 passes and 2% less at 1024; 8
  rounds instead of 4 give the room 5% more noise at 64 passes and 1% less at
  1024, and give ALab the same noise at 64 passes and 4% less at 1024.
