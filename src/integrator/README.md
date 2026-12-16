# integrator

The light transport the devices run: today a placeholder, which traces
each camera ray to its first hit and takes its base color, seen at the four
wavelengths of its path, its depth and its normal, where the wavefront path
tracer of
`docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md` will
stand. This module will hold what each of its stages computes for one path;
how the paths are queued and scheduled will be each backend's
(`docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md`).

Header-only and single-source: clang compiles it into the CPU devices and
nvcc into the GPU devices' kernels. It is the one rendering module that
depends on the others, `sampling`, `spectrum`, `camera`, `film` and `light`,
and on `device` and `math`; the devices' backends depend on it, and supply the
one stage it leaves to each, the trace of a ray, by Embree on a CPU and by
OptiX on a GPU (`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).

Public headers (`include/umbra/integrator/`):

- `camera_samples.h`: `DrawCameraSamples`, the samples a camera ray
  takes, drawn from the sampler by domain, the filter's mapped to an
  offset within the pixel; and `DrawWavelengths`, the wavelengths of its
  path.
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
