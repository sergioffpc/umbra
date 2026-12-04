# Roadmap

What umbra intends to do, and not to do, from December 2026 through
December 2027. Each item is a GitHub issue, where its detail and its state
live; this file gives the direction and the order. The maintainer reviews
it when a stage ends, and at least once a year (see
[GOVERNANCE.md](GOVERNANCE.md)). Until 1.0.0, any release may break
compatibility (see *Compatibility policy* in
[CONTRIBUTING.md](CONTRIBUTING.md#compatibility-policy)).

## Where umbra is

The pipeline from a USD stage to the files is complete: umbra reads a scene
through Hydra, commits it to every CPU NUMA node and NVIDIA GPU of the
machine, or of each render node of a cluster, renders it in sample passes, and
writes its render products as OpenEXR files, denoised, with checkpoints to
suspend and resume a run. What it does not have yet is an integrator that
shades light: `color` holds the unlit base color of what each camera ray
meets first (see the README's *Status*).

## What umbra intends to do

### 1. The path tracer

The integrator, mapped in
[#100](https://github.com/sergioffpc/umbra/issues/100): a wavefront path
tracer whose stage kernels are written once and compiled for the CPU and
for CUDA, in this order:

1. Record its decision as ADR 0011
   ([#101](https://github.com/sergioffpc/umbra/issues/101)).
2. Render end to end on `cpu0`
   ([#102](https://github.com/sergioffpc/umbra/issues/102)).
3. Run on the GPU through OptiX
   ([#103](https://github.com/sergioffpc/umbra/issues/103)).
4. Render on every device at once, the work split by each device's speed
   ([#104](https://github.com/sergioffpc/umbra/issues/104)).
5. Shade material networks through OSL, on the CPU and on the GPU
   ([#105](https://github.com/sergioffpc/umbra/issues/105)).

### 2. What the path tracer makes possible

Once the path tracer renders, the features that need it, each still to be
triaged and ordered:

- Lights: emissive meshes sampled as emitters
  ([#88](https://github.com/sergioffpc/umbra/issues/88)), IES profiles
  ([#94](https://github.com/sergioffpc/umbra/issues/94)), portal lights
  for the dome light ([#95](https://github.com/sergioffpc/umbra/issues/95)).
- Geometry: basis curves
  ([#91](https://github.com/sergioffpc/umbra/issues/91)), points
  ([#92](https://github.com/sergioffpc/umbra/issues/92)), volumes
  ([#93](https://github.com/sergioffpc/umbra/issues/93)), displacement
  ([#96](https://github.com/sergioffpc/umbra/issues/96)), Ptex textures
  ([#61](https://github.com/sergioffpc/umbra/issues/61)), and particle
  caches through a USD file format plugin
  ([#415](https://github.com/sergioffpc/umbra/issues/415)).
- The film: the camera's physical exposure
  ([#90](https://github.com/sergioffpc/umbra/issues/90)), LPE render vars
  ([#97](https://github.com/sergioffpc/umbra/issues/97)) and primvar render
  vars ([#550](https://github.com/sergioffpc/umbra/issues/550)).
- Sampling: adaptive sampling
  ([#233](https://github.com/sergioffpc/umbra/issues/233)), and an
  evaluation of Open PGL path guiding
  ([#28](https://github.com/sergioffpc/umbra/issues/28)).
- The report of a render on stderr
  ([#71](https://github.com/sergioffpc/umbra/issues/71)), and benchmarks
  re-baselined under the path tracer
  ([#385](https://github.com/sergioffpc/umbra/issues/385)), with huge
  pages measured on the CPU device
  ([#255](https://github.com/sergioffpc/umbra/issues/255)).

### 3. Alongside: the structure and the cluster

- Resolve the findings of the architecture review
  ([#423](https://github.com/sergioffpc/umbra/issues/423)).
- Give the scheduling of products and frames one interface that devices
  and the render nodes of a cluster both satisfy
  ([#429](https://github.com/sergioffpc/umbra/issues/429)).
- Have a periodic checkpoint hold what the render nodes render
  ([#437](https://github.com/sergioffpc/umbra/issues/437)).

## What umbra does not intend to do

- An interactive viewport, or a scene format or editor of its own: scenes
  enter only through Hydra
  ([ADR 0006](docs/adr/0006-scenes-enter-through-hydra.md),
  [ADR 0012](docs/adr/0012-umbra-is-a-hydra-renderer.md)).
- Operating systems other than Linux, GPU vendors other than NVIDIA, or
  GPU rendering on arm64, where CUDA and OptiX are not built
  ([docs/architecture.md](docs/architecture.md#2-constraints)).
- A BVH of its own: Embree and OptiX build theirs.
- Many-light sampling, for now
  ([#100](https://github.com/sergioffpc/umbra/issues/100)).
