# Roadmap

What umbra intends to do, and not to do, from December 2026 through
December 2027. Each item is a GitHub issue, which holds its detail and its
state. Each release is a GitHub milestone that holds its issues. This file
gives the direction and the order. The maintainer (see
[GOVERNANCE.md](GOVERNANCE.md)) reviews it when a release ships, and at
least once per year. Until 1.0.0, any release may break compatibility (see
*Compatibility policy* in
[CONTRIBUTING.md](CONTRIBUTING.md#compatibility-policy)).

## Where umbra is

The pipeline from a USD stage to the files is complete. umbra does these
steps:

1. It reads a scene through Hydra.
2. It commits the scene to every CPU NUMA node and NVIDIA GPU of the
   machine, or of each render node of a cluster.
3. It renders the scene in sample passes.
4. It writes its render products as OpenEXR files, with checkpoints to
   suspend and resume a run. `umbra denoise` then denoises the frames on disk.

umbra shades light on its CPU and GPU devices. A path tracer carries light
from the lights to the camera, over any number of matte surfaces. penumbra is umbra's render farm manager. It queues jobs across
hosts, and runs each task of a job as a container of umbra's release image
(see the README's *penumbra, umbra's render farm*).

## Releases

Each release so far laid one part:

- 0.1.0 laid umbra's foundations.
- 0.2.0 settled the command line.
- 0.3.0 gave umbra a render farm manager.
- 0.4.0 laid the ground the integrator is written on. The build, rather
  than review, catches the integrator's mistakes.
- 0.5.0 rendered light end to end on the CPU.
- 0.6.0 rendered on every device at once: the CPU and, through OptiX, the GPU.

[#100](https://github.com/sergioffpc/umbra/issues/100) maps the integrator. It is a wavefront path tracer. Its math is
written once and compiled for the CPU and for CUDA. Each kind of device
schedules it its own way ([ADR 0071](docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)).
Its issues open 0.5.0 and run through 0.8.0. Each later release builds on what
the one before it renders. Within a release, the order below is the order of
the work.

### [0.1.0: the foundations](https://github.com/sergioffpc/umbra/milestone/10)

**Released on 2026-11-25.**

- The `umbra` executable. It lists the render devices, renders on them,
  and prints its version and help. It logs its diagnostics to stderr, and
  stops with a fatal error on a CPU below its baseline.
- The toolchain and pinned dependencies.
- The devcontainer.
- The git hooks and CI that check every commit.
- The signed release image.
- The Developer Certificate of Origin.

### [0.2.0: the command line settles](https://github.com/sergioffpc/umbra/milestone/8)

**Released on 2026-12-06; 0.2.1 on 2026-12-07.**

- The run directory decides what a run does
  ([#563](https://github.com/sergioffpc/umbra/issues/563)).
- The coordinator node chooses the film interval
  ([#565](https://github.com/sergioffpc/umbra/issues/565)).
- `umbra join` names a render node ([#569](https://github.com/sergioffpc/umbra/issues/569)).
- A movie is never overwritten ([#567](https://github.com/sergioffpc/umbra/issues/567)).
- tev is named as a URL ([#562](https://github.com/sergioffpc/umbra/issues/562)).
- Ctrl-C is confirmed and Ctrl-Z explained ([#568](https://github.com/sergioffpc/umbra/issues/568)).

### [0.3.0: penumbra, umbra's render farm manager](https://github.com/sergioffpc/umbra/milestone/7)

**Released on 2026-12-09.**

penumbra splits jobs into tasks and queues them first in, first out. An
agent on each host runs the tasks as containers of umbra's release image
([ADR 0054](docs/adr/0054-penumbra-is-umbras-render-farm-manager.md),
[ADR 0055](docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md),
[ADR 0056](docs/adr/0056-a-tasks-run-directory-decides-its-state.md)).

1. `umbra render --dry-run`, which checks a render without rendering it
   ([#630](https://github.com/sergioffpc/umbra/issues/630)).
2. The engine, which holds the queue and the hosts ([#631](https://github.com/sergioffpc/umbra/issues/631), [#632](https://github.com/sergioffpc/umbra/issues/632)), and
   its HTTP API for scripts and tools ([#640](https://github.com/sergioffpc/umbra/issues/640), [#641](https://github.com/sergioffpc/umbra/issues/641)).
3. The agent, which runs each task in a container ([#633](https://github.com/sergioffpc/umbra/issues/633)).
4. The command line ([#634](https://github.com/sergioffpc/umbra/issues/634)), the penumbra image and wheel
   ([#635](https://github.com/sergioffpc/umbra/issues/635)), and the users' documentation ([#636](https://github.com/sergioffpc/umbra/issues/636)).

### [0.4.0: the ground the path tracer stands on](https://github.com/sergioffpc/umbra/milestone/15)

**Released on 2026-12-14.**

The integrator is the code where a mistake is silent: a wrong coordinate
space, a pdf in the wrong measure, a missing cosine. The types and tests
that catch those mistakes land before the integrator is written. So do the
documents and the feedback loop that a person or an agent writes it from.
The integrator's decision is recorded already ([#101](https://github.com/sergioffpc/umbra/issues/101), [ADR 0011](docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md)).

1. Types: points, vectors and normals typed by their coordinate space
   ([#722](https://github.com/sergioffpc/umbra/issues/722)), then unit-length directions and the measures the integrator
   mixes ([#723](https://github.com/sergioffpc/umbra/issues/723)).
2. Tests: property-based tests for the math and sampling helpers
   ([#724](https://github.com/sergioffpc/umbra/issues/724)), a harness for the integrator's physical properties ([#725](https://github.com/sergioffpc/umbra/issues/725)),
   and reference image tests ([#726](https://github.com/sergioffpc/umbra/issues/726)).
3. Documents for agents: a `CLAUDE.md` that stands on its own for the daily
   work ([#727](https://github.com/sergioffpc/umbra/issues/727)).
4. The feedback loop: `forge check` runs only the tests a change needs
   ([#729](https://github.com/sergioffpc/umbra/issues/729)), and Claude Code's hooks and permissions are set for the
   repository ([#730](https://github.com/sergioffpc/umbra/issues/730)).
5. Details: shadowed names are errors ([#731](https://github.com/sergioffpc/umbra/issues/731)), source files have a size
   limit and every file over it is split along clean boundaries
   ([#732](https://github.com/sergioffpc/umbra/issues/732)), and forge and the checks write machine-readable diagnostics
   ([#733](https://github.com/sergioffpc/umbra/issues/733)).

### [0.5.0: the path tracer on the CPU](https://github.com/sergioffpc/umbra/milestone/1)

**Released on 2026-12-17.**

umbra shades light end to end on `cpu0`.

1. Render end to end on `cpu0` through the wavefront path tracer
   ([#102](https://github.com/sergioffpc/umbra/issues/102), [ADR 0011](docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md)), spectrally, each path carrying four wavelengths
   led by a hero ([#586](https://github.com/sergioffpc/umbra/issues/586), [ADR 0050](docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md)).
2. Guard the film against what a path tracer can produce: NaN and infinite
   samples dropped and counted ([#600](https://github.com/sergioffpc/umbra/issues/600)).
3. The film: the camera's physical exposure ([#90](https://github.com/sergioffpc/umbra/issues/90)).

### [0.6.0: every device](https://github.com/sergioffpc/umbra/milestone/2)

**Released on 2026-12-20.**

umbra renders on every device of a machine at once: its CPUs and its GPUs.

1. Run the path tracer on the GPU through OptiX ([#103](https://github.com/sergioffpc/umbra/issues/103)).
2. Render on every device at once, the work split by each device's speed
   ([#104](https://github.com/sergioffpc/umbra/issues/104)).

### [0.7.0: scheduling and path guiding](https://github.com/sergioffpc/umbra/milestone/3)

**Released on 2026-12-31.**

umbra orders its work so that a frame and a sequence show early, and finds the
light that is hard to find with less noise.

1. A run renders on CPU devices or GPU devices, and never both
   ([#1424](https://github.com/sergioffpc/umbra/issues/1424), [ADR 0096](docs/adr/0096-a-run-uses-one-kind-of-device.md)). Done.
2. Every frame of a sequence stops at a given pass, with its images written, so
   the sequence is reviewed before the rest renders ([#1416](https://github.com/sergioffpc/umbra/issues/1416),
   [ADR 0090](docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md)). Done.
3. Each image tile renders through all its passes before the next one, in an
   order that the stage chooses, so a device reads the texture tiles of an image
   tile once ([#1435](https://github.com/sergioffpc/umbra/issues/1435), [ADR 0094](docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md)).
4. Path guiding with Open PGL. A field learned in a learning phase before each
   frame guides the bounces of every render node
   ([#1417](https://github.com/sergioffpc/umbra/issues/1417), [ADR 0095](docs/adr/0095-path-guiding-learns-before-the-image-renders.md)): on CPU devices, then on GPU
   devices ([#1449](https://github.com/sergioffpc/umbra/issues/1449)). Its numbers come from measurements
   ([#1448](https://github.com/sergioffpc/umbra/issues/1448)), and a render var shows the direction it learned
   ([#1430](https://github.com/sergioffpc/umbra/issues/1430)).
5. The comments and documents say what umbra is in plain words
   ([#1217](https://github.com/sergioffpc/umbra/issues/1217)). Done. `umbra stats` shows a run's rays, memory and
   checkpoints, and marks the figures that deserve attention. A run and penumbra
   recover from more failures. Done.
6. A rectangle of the image renders alone, with `--crop` ([#1527](https://github.com/sergioffpc/umbra/issues/1527)). Done.
7. `umbra denoise` denoises the frames of an animation on disk, in a command of
   its own ([#1542](https://github.com/sergioffpc/umbra/issues/1542)). Done.
8. `umbra check` says whether a frame fits each device, and what takes the
   memory ([#1586](https://github.com/sergioffpc/umbra/issues/1586)), and a device that runs out at a commit says what took
   its memory ([#1583](https://github.com/sergioffpc/umbra/issues/1583)).
9. `umbra stats` names the frames of a sequence to look at before its movie is
   made ([#1550](https://github.com/sergioffpc/umbra/issues/1550)).

### [0.8.0: fixes and simplifications](https://github.com/sergioffpc/umbra/milestone/24)

A review of the code found memory and files that a long run or a farm keeps
for good, and algorithms and flows that are written more than once.

1. What a run keeps, and the failures that stop a farm: the coordinator node's
   sockets and threads of render nodes that left ([#1626](https://github.com/sergioffpc/umbra/issues/1626)) and its records of
   finished frames ([#1630](https://github.com/sergioffpc/umbra/issues/1630)), the host copies of a mesh ([#1628](https://github.com/sergioffpc/umbra/issues/1628)), the
   temporary file of a killed `umbra encode` or `umbra denoise` ([#1631](https://github.com/sergioffpc/umbra/issues/1631)),
   and the penumbra engine and agent ([#1627](https://github.com/sergioffpc/umbra/issues/1627), [#1629](https://github.com/sergioffpc/umbra/issues/1629), [#1632](https://github.com/sergioffpc/umbra/issues/1632)).
2. Each algorithm and flow written once ([#1633](https://github.com/sergioffpc/umbra/issues/1633)): in the network and the
   base ([#1634](https://github.com/sergioffpc/umbra/issues/1634)), the coordinator ([#1635](https://github.com/sergioffpc/umbra/issues/1635)), the render frontend ([#1636](https://github.com/sergioffpc/umbra/issues/1636)),
   the devices ([#1637](https://github.com/sergioffpc/umbra/issues/1637)), the umbra app ([#1638](https://github.com/sergioffpc/umbra/issues/1638)) and penumbra ([#1639](https://github.com/sergioffpc/umbra/issues/1639)).

### [0.9.0: materials](https://github.com/sergioffpc/umbra/milestone/17)

1. Shade material networks through OSL, on the CPU and on the GPU
   ([#105](https://github.com/sergioffpc/umbra/issues/105)).
2. Read each texture at the mip level of the ray's footprint, the area of the
   surface that the ray stands for ([#1204](https://github.com/sergioffpc/umbra/issues/1204)). How a path carries its
   footprint is decided with the first texture read: ray differentials, ray
   cones, or the roughness of the path.
3. What the networks carry: normal maps ([#582](https://github.com/sergioffpc/umbra/issues/582)), opacity cutouts and
   stochastic presence decided in traversal ([#593](https://github.com/sergioffpc/umbra/issues/593), [ADR 0047](docs/adr/0047-opacity-is-decided-in-traversal-by-a-presence-program.md)), Ptex
   textures through a cache per CPU device ([#61](https://github.com/sergioffpc/umbra/issues/61)), and subsurface
   scattering through a random walk ([#580](https://github.com/sergioffpc/umbra/issues/580)).
4. The shadow terminator of low-polygon meshes smoothed
   ([#1114](https://github.com/sergioffpc/umbra/issues/1114)).
5. An asset rendered in a neutral studio with `umbra lookdev`, which is also
   a test scene for the materials ([#1529](https://github.com/sergioffpc/umbra/issues/1529)).

### [0.10.0: lights, geometry and volumes](https://github.com/sergioffpc/umbra/milestone/4)

1. Lights: emissive meshes sampled as emitters ([#88](https://github.com/sergioffpc/umbra/issues/88)), and many
   emitters sampled through a hierarchy of them ([#1113](https://github.com/sergioffpc/umbra/issues/1113)).
2. Geometry: displacement ([#96](https://github.com/sergioffpc/umbra/issues/96)), basis curves ([#91](https://github.com/sergioffpc/umbra/issues/91)) with a hair
   BSDF ([#594](https://github.com/sergioffpc/umbra/issues/594)), and points ([#92](https://github.com/sergioffpc/umbra/issues/92)).
3. Volumes ([#93](https://github.com/sergioffpc/umbra/issues/93)).
4. Velocity motion blur from USD velocities ([#591](https://github.com/sergioffpc/umbra/issues/591)), for meshes,
   points and volumes.
5. The evaluation of how the path tracer reaches light that camera paths
   seldom find. Three methods reach the same hard light in different ways:
   Open PGL path guiding ([#28](https://github.com/sergioffpc/umbra/issues/28)), bidirectional transport by BDPT or VCM
   ([#587](https://github.com/sergioffpc/umbra/issues/587)), and manifold next event estimation for caustics through
   glass ([#583](https://github.com/sergioffpc/umbra/issues/583)). They are compared together on the same scenes. Path
   guiding is built in 0.7.0, so the comparison starts from it.
6. `umbra explain` says why a pixel looks as it does, and where the paths of
   two renders part, a CPU render against a GPU render first ([#1526](https://github.com/sergioffpc/umbra/issues/1526)).
7. A measurement of whether a guiding field shared between frames guides better
   than one per frame, learned in a step of its own, `umbra learn` ([#1541](https://github.com/sergioffpc/umbra/issues/1541)).

### [0.11.0: camera, film and compositing](https://github.com/sergioffpc/umbra/milestone/5)

1. The camera: the lens attributes Hydra already carries ([#597](https://github.com/sergioffpc/umbra/issues/597)).
2. Sampling: adaptive sampling decided by the holder of a zone ([#233](https://github.com/sergioffpc/umbra/issues/233),
   [ADR 0097](docs/adr/0097-adaptive-sampling-is-decided-by-the-holder-of-a-zone.md)), and the variance render vars that say how converged each
   pixel is ([#616](https://github.com/sergioffpc/umbra/issues/616)), which films hold as means ([ADR 0043](docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md)).
3. Render vars: LPE run as umbra's own tables ([#97](https://github.com/sergioffpc/umbra/issues/97), [ADR 0046](docs/adr/0046-light-path-expressions-run-as-umbras-own-tables.md)).
4. Compositing, on top of visibility per ray type ([#584](https://github.com/sergioffpc/umbra/issues/584)) and light and
   shadow linking ([#618](https://github.com/sergioffpc/umbra/issues/618)), as [ADR 0041](docs/adr/0041-lights-link-and-prims-choose-their-rays.md) decides: holdout mattes
   ([#577](https://github.com/sergioffpc/umbra/issues/577)).
5. On top of the light path expressions: a report of how much of a region's
   light each light gives ([#1551](https://github.com/sergioffpc/umbra/issues/1551)), and light colors and
   intensities proposed from a reference image ([#1530](https://github.com/sergioffpc/umbra/issues/1530)).

### [0.12.0: cameras](https://github.com/sergioffpc/umbra/milestone/11)

A camera is a thin lens, a lens prescription or a panoramic projection,
each giving the dicing its magnification ([ADR 0049](docs/adr/0049-a-camera-is-a-thin-lens-or-a-lens-prescription.md)).

1. Projections: panoramic cameras ([#575](https://github.com/sergioffpc/umbra/issues/575)), omni-directional stereo for
   them ([#576](https://github.com/sergioffpc/umbra/issues/576)), and extra clipping planes ([#603](https://github.com/sergioffpc/umbra/issues/603)).
2. The lens and the shutter: a polygonal aperture and the shutter opening
   curve ([#598](https://github.com/sergioffpc/umbra/issues/598)), a tilted lens ([#590](https://github.com/sergioffpc/umbra/issues/590)), a rolling shutter ([#589](https://github.com/sergioffpc/umbra/issues/589)), and
   a realistic lens system traced from its prescription ([#612](https://github.com/sergioffpc/umbra/issues/612)).
3. Re-baseline the benchmarks under the path tracer ([#385](https://github.com/sergioffpc/umbra/issues/385)),
   measure huge pages on the CPU device ([#255](https://github.com/sergioffpc/umbra/issues/255)), and measure umbra against
   Cycles and pbrt-v4 in time to equal noise ([#1116](https://github.com/sergioffpc/umbra/issues/1116)).

### [0.13.0: render vars and compositing](https://github.com/sergioffpc/umbra/milestone/12)

1. What needs only the first hit: Cryptomatte ([#574](https://github.com/sergioffpc/umbra/issues/574)), whose ranked
   coverage films hold ([ADR 0043](docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md)), motion vectors ([#599](https://github.com/sergioffpc/umbra/issues/599)) and primvar
   render vars ([#550](https://github.com/sergioffpc/umbra/issues/550)), named as Hydra names its outputs ([ADR 0052](docs/adr/0052-render-vars-are-named-as-hydra-names-them.md)).
2. Spectral render vars: radiance per wavelength band ([#615](https://github.com/sergioffpc/umbra/issues/615)) and
   spectral camera response curves ([#596](https://github.com/sergioffpc/umbra/issues/596)), one of the responses a render
   var may choose ([ADR 0045](docs/adr/0045-colors-may-be-spectra-and-vars-choose-a-response.md)).
3. Deep OpenEXR of ranked surfaces ([#588](https://github.com/sergioffpc/umbra/issues/588), [ADR 0051](docs/adr/0051-deep-pixels-hold-ranked-surfaces.md)).
4. Compositing: a shadow catcher ([#579](https://github.com/sergioffpc/umbra/issues/579)) and render layers ([#578](https://github.com/sergioffpc/umbra/issues/578)).
5. The command line: the report of a render on stderr ([#71](https://github.com/sergioffpc/umbra/issues/71)).
6. `umbra pick` names the prim and the material behind a pixel, from the
   Cryptomatte ids ([#1547](https://github.com/sergioffpc/umbra/issues/1547)).
7. `umbra denoise` across neighboring frames, from the motion vectors, so that
   an animation does not flicker ([#1556](https://github.com/sergioffpc/umbra/issues/1556)).
8. The spectral responses of film stocks and real sensors, beside the camera
   response curves ([#1543](https://github.com/sergioffpc/umbra/issues/1543)).
9. A check of a scene before it renders, and a map of what each part of the
   image costs ([#1528](https://github.com/sergioffpc/umbra/issues/1528)).

### [0.14.0: measured materials](https://github.com/sergioffpc/umbra/milestone/13)

Dispersion ([#595](https://github.com/sergioffpc/umbra/issues/595)), measured spectra for conductors, glasses and lights
given in place of RGB ([#614](https://github.com/sergioffpc/umbra/issues/614), [ADR 0045](docs/adr/0045-colors-may-be-spectra-and-vars-choose-a-response.md)), and measured BSDFs ([#613](https://github.com/sergioffpc/umbra/issues/613)).

Fluorescent materials, which absorb light of one wavelength and
emit another ([#1538](https://github.com/sergioffpc/umbra/issues/1538)).

### [0.15.0: lights and geometry beyond the essentials](https://github.com/sergioffpc/umbra/milestone/14)

1. Lights: IES profiles ([#94](https://github.com/sergioffpc/umbra/issues/94)), portal lights for the dome light
   ([#95](https://github.com/sergioffpc/umbra/issues/95)), and a physical sky ([#581](https://github.com/sergioffpc/umbra/issues/581)).
   The artistic controls of UsdLux, as [ADR 0087](docs/adr/0087-lights-take-artistic-controls.md) decides: focus and
   cone softness ([#1411](https://github.com/sergioffpc/umbra/issues/1411)), diffuse and specular scales ([#1412](https://github.com/sergioffpc/umbra/issues/1412)), and shadow controls ([#1413](https://github.com/sergioffpc/umbra/issues/1413)).
2. Nested dielectrics by priority ([#592](https://github.com/sergioffpc/umbra/issues/592)), which need their interior
   media.
3. Geometry: particle caches through a USD file format plugin ([#415](https://github.com/sergioffpc/umbra/issues/415)),
   and Gaussian splats rendered as the light they captured ([#602](https://github.com/sergioffpc/umbra/issues/602),
   [ADR 0048](docs/adr/0048-gaussian-splats-are-captured-light.md)).
4. The views and cameras that train a Gaussian splat of a scene, the reverse of
   [#602](https://github.com/sergioffpc/umbra/issues/602) ([#1539](https://github.com/sergioffpc/umbra/issues/1539)).
5. Models of other formats through OpenUSD's file format plugins, with a
   camera, lights and settings supplied when a file holds none ([#1555](https://github.com/sergioffpc/umbra/issues/1555)).

### [0.16.0: the loop from a change to its result](https://github.com/sergioffpc/umbra/milestone/18)

umbra shortens the time from a change of a scene to its image, on top of the
crop of 0.7.0.

1. A rectangle of a finished frame patched, with a warning when the seam
   shows ([#1532](https://github.com/sergioffpc/umbra/issues/1532)).
2. A shot that renders again keeps the frames whose scene did not change
   ([#1549](https://github.com/sergioffpc/umbra/issues/1549)), and a frame renders again only what a change affects
   ([#1533](https://github.com/sergioffpc/umbra/issues/1533)).
3. A visual history of a scene's renders, with what changed between them
   ([#1531](https://github.com/sergioffpc/umbra/issues/1531)).
4. A suggested fix tried as a USD layer, with the crop before and after
   ([#1548](https://github.com/sergioffpc/umbra/issues/1548)).

### [0.17.0: fitting into a pipeline](https://github.com/sergioffpc/umbra/milestone/21)

umbra takes its place among the other tools of a studio.

1. A scene packed with every file it reads, with `umbra pack`
   ([#1545](https://github.com/sergioffpc/umbra/issues/1545)), and an image that records how it was made and is verified
   against its scene ([#1537](https://github.com/sergioffpc/umbra/issues/1537)).
2. A Python package over umbra's commands and files ([#1554](https://github.com/sergioffpc/umbra/issues/1554)), and
   umbra's commands served to AI assistants ([#1553](https://github.com/sergioffpc/umbra/issues/1553)).
3. Workstations that render while nobody uses them ([#1546](https://github.com/sergioffpc/umbra/issues/1546)).

### [0.18.0: light and sound in time](https://github.com/sergioffpc/umbra/milestone/22)

umbra uses the time a path takes to arrive: for the sound of a scene, as
impulse responses from the same USD stage ([#1535](https://github.com/sergioffpc/umbra/issues/1535)), and for light in slow
motion ([#1536](https://github.com/sergioffpc/umbra/issues/1536)).

### [0.19.0: real-time engines](https://github.com/sergioffpc/umbra/milestone/23)

umbra serves the engines that draw a frame in milliseconds: lightmaps and light
probes baked by umbra ([#1534](https://github.com/sergioffpc/umbra/issues/1534)), and an engine's frame compared with
umbra's render of the same scene ([#1540](https://github.com/sergioffpc/umbra/issues/1540)).

## What umbra does not intend to do

- An interactive viewport, or a scene format or editor of its own: scenes
  enter only through Hydra
  ([ADR 0006](docs/adr/0006-scenes-enter-through-hydra.md),
  [ADR 0012](docs/adr/0012-umbra-is-a-hydra-renderer.md)).
- Operating systems other than Linux, or GPU vendors other than NVIDIA
  ([docs/architecture.md](docs/architecture.md#2-constraints)).
- A BVH of its own: Embree and OptiX build theirs.
- A time limit of its own: the scheduler that runs umbra on a farm limits
  a run's time by SIGTERM, which suspends it
  ([ADR 0053](docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md)).
- Per-object caustics.
