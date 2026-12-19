# integrator

The integrator is the light transport that the devices run. This module holds
what one path computes at each of its wavefront stages. Each device backend
lays out its paths in memory, and walks them through the wavefront stages, in
its own way
(`docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md`).

- A CPU device renders the path tracer. Its camera rays show the lights they
  meet. At each surface, a path draws a point on a light. Its BSDF draws a
  direction for the path to go on. Russian roulette ends the path.
- A GPU device renders a placeholder: the base color of the first surface each
  camera ray meets, without any light.

The module is header-only and single-source. Clang compiles it into the CPU
devices, and nvcc into the GPU devices' kernels. It is the one rendering
module that depends on the others: `sampler`, `density`, `spectrum`,
`camera`, `pixel`, `light` and `material`. It also depends on `film`,
`product`, `colorimetry`, `math`, `quantity` and `core`. The device backends
depend on it. They supply the trace of a ray: Embree on a CPU, and OptiX on a
GPU. See
`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`.

Public headers (`include/umbra/render/backend/integrator/`):

- `camera_samples.h`: how a path starts. `PixelSampling` says what a batch
  samples its pixels with. `SamplerOf` gives the random numbers of one sample.
  `DrawCameraSamples` draws from them where the camera ray crosses the pixel
  and the lens, and when. `DrawWavelengths` draws the path's wavelengths.
- `direct_light.h`: the light of a light at a vertex of a path. This file owns
  the theory of light transport, the rendering equation.
  `DrawLightUniforms` draws the numbers that choose a point on a light.
  `UnoccludedLight` is the light that the surface sends on when nothing blocks
  it, weighed against the BSDF. `ShadowRayBetween` is the ray that tests for
  a blocker. `BsdfAt` is the BSDF of a `PathVertex`. `SampleDirectLight`
  chooses the light and does all of this for one vertex.
- `path_throughput.h`: what a path carries from vertex to vertex. This file
  owns the estimator of a whole path. `PathWeight` holds the path's throughput
  and its ratios. `LightSampled` weighs a light that next event estimation
  draws. `LightMet` weighs a light that a BSDF's ray meets. Both use multiple
  importance sampling. `Scatter` carries the path through a vertex.
  `Roulette` ends the path at random once it has bounced
  `kBouncesBeforeRoulette` times.
- `indirect_light.h`: how a path goes on from a vertex. `ContinuePath` draws
  the BSDF's direction and carries the path through the vertex. It plays
  Russian roulette, and moves the new ray's origin off the surface.
  `DrawBounceUniforms` draws the bounce's numbers. `NextVertex` gives the
  sampler of the next vertex. `ShadeVertex` does all a path does at a
  surface: it draws a light, and the ray along which the path goes on.
- `surface_met.h`: what a path takes of a surface that its ray meets.
  `SurfaceMet` is the hit as a device's trace finds it. `ShadedPointAt`
  gives the point to shade, moved off by its reach. `FirstSurfaceAt` gives
  what a camera ray's pixel sums.
- `light_met.h`: the light that a path's ray meets. `EscapedLight` is the
  light of the infinite emitters that a ray leaving the scene sees.
  `EmitterLight` is the light of an emitter's shape that a ray meets. Both
  weigh a ray that a BSDF drew against next event estimation.
- `pixel_sums.h`: `PixelSums` adds up the samples of one pixel, each a
  `PathSample` that `PathSampleOf` makes of a path's light. It drops a sample that is not finite, whole, and counts it.
  It gives the mean of the samples kept, the value that the film takes, and
  their count.
- `placeholder.h`: what a GPU device renders. `FirstHit` is what a camera ray
  meets first. `PlaceholderPixel` gives the sums of a pixel over a batch. It
  is a template over the trace.

`single_source_check.cu` calls the single-source functions of every rendering
module from kernels. So nvcc compiles them whenever the GPU module builds.
Nothing runs the kernels. `single_source.h` of `core` marks the
single-source functions.

The test support of `tests/render/backend/integrator/` tests the physical
properties of the rendering modules. The tests of the other rendering modules
share it (see **Testing policy** in `CONTRIBUTING.md`). It holds:

- the chi-square test of a sampling routine;
- the white furnace;
- the reciprocity of a BSDF;
- the agreement of the CPU's and the GPU's films;
- the noise of a color seen at four wavelengths;
- the light that a form factor predicts.
