# integrator

The integrator turns light paths into the colors of pixels. It is the code that
a device repeats for every sample of every pixel, and it uses every other
module of the render backend.

## From one path to the color of a pixel

A path is a chain of rays. It starts at the camera and goes from surface to
surface, toward the lights. Each sample of a pixel is one path:

1. **Start.** The path draws a place in the pixel, a point on the lens, a time
   and four wavelengths. They give the camera's ray (`camera_samples.h`).
2. **Trace.** The device finds what the ray meets: Embree does it on a CPU, and
   OptiX on a GPU.
   - A light, or nothing at all: the path adds the light that the ray sees, and
     ends (`light_met.h`).
   - A surface: the path takes the point where the ray meets it
     (`surface_met.h`), and goes on with step 3.
3. **Direct light.** The path draws a point on a light. A shadow ray asks
   whether the surface sees that point. If it does, the light adds to the path
   (`direct_light.h`).
4. **Bounce.** The surface's BSDF draws a direction for the path to go on. The
   path goes back to step 2 with the new ray (`indirect_light.h`). A path that
   carries little light may end here instead, by Russian roulette
   (`path_throughput.h`). Where the device holds a guiding field, the field
   draws half of the directions, and the BSDF the other half. The light of
   step 3 and the direction are then weighed by the density of that mix
   (`guided_bsdf.h`).
5. **Color.** When the path has ended, the light that it found at its four
   wavelengths becomes a color. The pixel's value is the mean over all of its
   paths (`pixel_sums.h`).

At each surface, a part of the light is lost. So the light that a path finds
counts less, the more surfaces lie between that light and the camera. The path
carries that share with it, as its path throughput (`path_throughput.h`).

A CPU device and a GPU device call the same functions of this module, so they
render the same light. Each lays out its paths in memory, and walks them
through these steps, in its own way
(`docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md`).

## The module

The module is header-only and single-source. Clang compiles it into the CPU
devices, and nvcc into the GPU devices' kernels. It is the one rendering module
that depends on the others: `sampler`, `density`, `spectrum`, `camera`,
`pixel`, `light`, `material` and `guiding`. It also depends on `film`,
`pass`, `product`, `colorimetry`, `math`, `quantity` and `core`. The device backends depend on it.
They supply the trace of a ray: Embree on a CPU, and OptiX on a GPU. See
`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`.

Public headers (`include/umbra/render/backend/integrator/`):

- `camera_samples.h`: how a path starts. `PixelSampling` says what a batch
  samples its pixels with. `SamplerOf` gives the random numbers of one sample.
  `DrawCameraSamples` draws from them where the camera's ray crosses the pixel
  and the lens, and when. `DrawWavelengths` draws the path's wavelengths.
- `surface_met.h`: what a path takes from a surface that its ray meets.
  `SurfaceMet` is the hit as a device's trace finds it, with the point met
  and where the rays that leave it start. `SurfacePointAlong` finds those
  along the ray, from the point's reach, for a surface tested in software.
  `ShadedPointAt` gives the point to shade. `FirstSurfaceAt` gives what the
  pixel of a camera ray averages, with the guiding field's main direction
  when the product shows it.
- `direct_light.h`: the direct light at a vertex of a path. This file owns the
  theory of light transport: the rendering equation, the cosine factor and the
  shadow ray. `DrawLightUniforms` draws the numbers that choose a point on a
  light. `UnoccludedLight` is the light that the surface sends on when nothing
  blocks it. `ShadowRayBetween` is the ray that tests for a blocker. `BsdfAt`
  is the BSDF of a `PathVertex`. `SampleDirectLight` chooses the light and does
  all of this for one vertex, but for tracing the shadow ray.
- `indirect_light.h`: how a path goes on from a vertex. This file owns what a
  path, a bounce and indirect light are. `DrawBounceUniforms` draws the
  bounce's numbers. `ContinuePath` draws the direction, carries the path
  through the vertex, plays Russian roulette, and moves the new ray's origin
  off the surface. `NextVertex` gives the sampler of the next vertex.
  `ShadeVertex` does all that a path does at a surface, with what it reads of
  the scene in a `ShadingScene`: the lights, the spectral tables, and the
  frame's guiding field when the device holds one. Its template parameter
  says how the device reads the region it chooses: a CPU device's
  `ChosenRegion`, or a GPU device's `StreamedRegion`.
- `guided_bsdf.h`: a bounce that a guiding field guides. This file owns the
  mix of the BSDF and the field, and the share of bounces that the field
  draws, `kGuidedShare`, one half. `DrawGuidingUniforms` draws the numbers
  that choose the field's region and the way of drawing. `GuidedBsdf` is the
  BSDF of one bounce mixed with the region that it chose: it draws from one
  or the other, never follows a direction under the surface, and gives the
  density of the mix. It is the BSDF alone where the field has nothing to say
  and for a BSDF with a delta lobe. `Guide` chooses the region once per
  bounce.
- `path_throughput.h`: what a path carries from vertex to vertex. This file
  owns the path throughput and Russian roulette, and says how the two ways of
  finding a light share it. `PathWeight` holds the path throughput and the hero
  ratios. `LightSampled` weighs a light that next event estimation draws.
  `LightMet` weighs a light that the path's own ray meets. `Scatter` carries
  the path through a vertex. `Roulette` ends the path at random, once it has
  bounced `kBouncesBeforeRoulette` times. A path counts its bounces as a
  `BounceCount`.
- `light_met.h`: the light that a path's own ray meets. `EscapedLight` is the
  light of the infinite emitters, which a ray sees when it leaves the scene.
  `EmitterLight` is the light of an emitter's shape that a ray meets.
- `light_samples.h`: how the bounces of a path give the light samples of a
  learning phase. This file owns the bounce record. `RecordOf` keeps a bounce,
  and `LightSampleOf` turns a record into a light sample once the path has
  ended.
- `pixel_sums.h`: `PixelSums` adds up the samples of one pixel. `PathSampleOf`
  makes each `PathSample` from the light that a path found. A sample that is
  not finite is dropped whole, and counted. `PixelSums` gives the mean of the
  samples kept, which the film takes, and their count.

The GPU's path tracer calls most single-source functions, so nvcc compiles them
whenever the GPU module builds. `single_source_check.cu` calls the rest from
kernels that nothing runs. `single_source.h` of `core` marks the single-source
functions.

## Test support

The files of `tests/render/backend/integrator/` test the physical properties of
the rendering modules, and the tests of the other modules share them (see
**Testing policy** in `CONTRIBUTING.md`):

- `chi_square.h`: whether random draws really fall as thickly as their density
  says.
- `white_furnace.h`: whether a white scene under an even sky disappears into
  the sky, as it does when no light is lost or made.
- `reciprocity.h`: whether a BSDF gives the same value when the two directions
  of the light swap.
- `device_agreement.h`: whether the films of a CPU device and a GPU device
  agree.
- `spectral_noise.h`: how noisy a color is, seen at four wavelengths.
- `form_factors.h`: the light that geometry predicts for a surface under a
  light.
- `seeded_uniforms.h`: random numbers that are the same on every run.
- `placed_light.h`: a light of the render data, for tests.
