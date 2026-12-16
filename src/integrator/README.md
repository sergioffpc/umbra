# integrator

The light transport that the devices run. This module holds what one path
computes at each of its stages. Each backend lays out its paths in memory, and
walks them through the stages, in its own way
(`docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md`).

- A CPU device renders the path tracer. Its camera rays show the lights they
  meet. At each surface a path meets, it draws a point on a light, and a
  direction its BSDF goes on along, until Russian roulette ends it.
- A GPU device renders a placeholder: the base color of the first surface each
  camera ray meets, without any light.

The module is header-only and single-source: clang compiles it into the CPU
devices, and nvcc into the GPU devices' kernels. It is the one rendering
module that depends on the others: `sampling`, `spectrum`, `camera`, `film`,
`light` and `material`. It also depends on `device` and `math`. The devices'
backends depend on it, and supply the trace of a ray, by Embree on a CPU and
by OptiX on a GPU. See
`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`.

Public headers (`include/umbra/integrator/`):

- `camera_samples.h`: how a path starts. `PixelSampling` says what a batch
  samples its pixels with, and `SamplerOf` gives the random numbers of one
  sample. `DrawCameraSamples` draws from them where the camera ray crosses the
  pixel and the lens, and when. `DrawWavelengths` draws the path's wavelengths.
- `direct_light.h`: the light of a light at a vertex of a path.
  `DrawLightUniforms` draws the numbers that choose a point on a light.
  `UnoccludedLight` is what the surface sends on of that light when nothing is
  in the way, weighed against the BSDF. `ShadowRayBetween` is the ray that
  finds out whether something is. `BsdfAt` is the BSDF of a `PathVertex`, and
  `SampleDirectLight` does all of it for one vertex, choosing the light. This
  file owns the theory of light transport, the rendering equation.
- `path_throughput.h`: what a path carries from vertex to vertex, its
  throughput and its ratios, in `PathWeight`. `LightSampled` and `LightMet`
  weigh a light that next event estimation draws, and one that a BSDF's ray
  meets, by multiple importance sampling. `Scatter` carries the path through
  a vertex, and `Roulette` ends it at random once it has bounced
  `kBouncesBeforeRoulette` times. This file owns the estimator of a whole
  path.
- `indirect_light.h`: how a path goes on from a vertex. `ContinuePath` draws
  the BSDF's direction, carries the path through the vertex, plays Russian
  roulette and moves the new ray's origin off the surface.
  `DrawBounceUniforms` draws its numbers, and `NextVertex` gives the sampler
  of the next vertex.
- `pixel_sums.h`: `PixelSums`, which adds up the samples of one pixel and gives
  their mean, the value that the film takes.
- `placeholder.h`: what a GPU device renders. `FirstHit` is what a camera ray
  meets first. `PlaceholderPixel` is the value of a pixel over a batch, a
  template over the trace.

`single_source_check.cu` calls the single-source functions of every
rendering module from a kernel, for nvcc to compile them whenever the GPU
module builds; nothing runs it. What marks them is core's
`single_source.h`.

Its physical properties are tested through the test support of
`tests/integrator/`, which the tests of the other rendering modules share
(see **Testing policy** in `CONTRIBUTING.md`): the chi-square test of a
sampling routine, the white furnace, the reciprocity of a BSDF, the
agreement of the CPU's and the GPU's films, the noise of a color seen at four
wavelengths, and the light that a form factor predicts.
