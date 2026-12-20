# sampler

The sampler every device draws its samples from. It is OpenQMC's
progressive multi-jittered (0,2) sequences, with blue noise between pixels,
behind one alias. This module explains Monte Carlo estimation, the
estimator, importance sampling, stratification and quasi-Monte Carlo points.
Every other module that samples points to it for that theory.

The module is header-only and single-source. clang compiles it into the CPU
devices, and nvcc into the GPU devices' kernels. It depends on `core`,
`quantity` and OpenQMC only. It knows nothing of cameras, films or devices: the caller
decides what each sample is for
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).
The densities that samples are drawn with are `density`'s
(`src/render/backend/density/README.md`).

Public headers (`include/umbra/render/backend/sampler/`):

- `sampler.h`:
  - `Sampler`: the sampler of one sample of one pixel at one frame.
  - `SamplerNumber`: the checked conversion of a frame's or a pass's number
    into the one a `Sampler` takes.
  - `kSamplerCacheSize` and `InitializeSamplerCache`: the tables each
    device initializes once, in its own memory.
  - `SampleDomain`: the domains a path's samples are drawn in. Each
    domain gives its quantity a pattern independent of the others.
