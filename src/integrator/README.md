# integrator

The light transport that the devices run. This module holds what one path
computes at each of its stages. Each backend lays out its paths in memory, and
walks them through the stages, in its own way
(`docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md`).

- A CPU device renders direct light. Its camera rays show the lights they
  meet, and the light that each surface receives straight from a light.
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

- `camera_samples.h`: `DrawCameraSamples`, the samples a camera ray
  takes, drawn from the sampler by domain, the filter's mapped to an
  offset within the pixel; and `DrawWavelengths`, the wavelengths of its
  path.
- `direct_light.h`: the light of a path's first hit. `DrawLightUniforms`
  draws the numbers that choose a point on a light. `UnoccludedLight` is what
  the surface sends on of that light when nothing is in the way.
  `ShadowRayBetween` is the ray that finds out whether something is. This file
  owns the theory of light transport, as far as umbra renders it.
- `placeholder.h`: `FirstHit`, the first hit of a camera ray as a
  device's trace finds it; `PixelSampling`, what a batch's pixels are
  sampled with; and `PlaceholderPixel`, the placeholder integrator's
  value of a pixel over a batch of passes, a template over the trace.

`single_source_check.cu` calls the single-source functions of every
rendering module from a kernel, for nvcc to compile them whenever the GPU
module builds; nothing runs it. What marks them is core's
`single_source.h`.

Its physical properties are tested through the test support of
`tests/integrator/`, which the tests of the other rendering modules share
(see **Testing policy** in `CONTRIBUTING.md`): the chi-square test of a
sampling routine, the white furnace, the reciprocity of a BSDF, the
agreement of the CPU's and the GPU's films, and the noise of a color seen at
four wavelengths.
