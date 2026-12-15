# sampling

The Monte Carlo sampling every device draws its samples from: OpenQMC's
progressive multi-jittered (0,2) sequences with blue noise between pixels,
behind one alias. It is where umbra explains Monte Carlo estimation, the
estimator, importance sampling, stratification and quasi-Monte Carlo
points, for every module that samples to point at.

Header-only and single-source: clang compiles it into the CPU devices and
nvcc into the GPU devices' kernels. It depends on `core` and OpenQMC
only, and knows nothing of cameras, films or devices: what each sample is
for is its caller's (`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).

Public headers (`include/umbra/sampling/`):

- `sampler.h`: `Sampler`, the sampler of one sample of one pixel at one
  frame; `SamplerNumber`, the checked conversion of a frame's or a pass's
  number into the one it takes; `kSamplerCacheSize` and
  `InitializeSamplerCache`, the tables each device initializes once, in its
  own memory; and `SampleDomain`, the domains a camera ray's samples are
  drawn in, each a pattern independent of the others'.
