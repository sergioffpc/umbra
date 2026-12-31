# sampler

The sampler gives a render its random numbers. Every device draws its samples
from it. A pixel's color is a sum over endlessly many rays of light, so umbra
estimates it from a few rays chosen at random. The random numbers come from
OpenQMC's progressive multi-jittered (0, 2) sequences, which spread the choices
evenly, with blue noise between pixels, which makes the error that is left look
finer.

`include/umbra/render/backend/sampler/sampler.h` explains the theory: integrals,
Monte Carlo estimation, noise, importance sampling, stratification, quasi-Monte
Carlo points, the PMJ02 sequence, sampling domains and blue noise. Every other
module that samples points to it.

The module is header-only and single-source: clang compiles it into the CPU
devices, and nvcc into the GPU devices' kernels
(`include/umbra/base/core/single_source.h`). It depends on `core`, `quantity`,
`math` and OpenQMC only. It knows nothing of cameras, films or devices: the caller
decides what each sample is for
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).
How likely each choice is to be drawn, its density, belongs to `density`
(`src/render/backend/density/README.md`).

Public headers (`include/umbra/render/backend/sampler/`):

- `sampler.h`:
  - `Sampler`: the sampler of one sample of one pixel at one frame.
  - `SamplerNumber`: the checked conversion of a frame's or a pass's number
    into the one a `Sampler` takes.
  - `kSamplerCacheSize` and `InitializeSamplerCache`: the tables each
    device fills once, in its own memory.
  - `SampleDomain`: the choices a path makes. Each draws in a domain of its
    own, so its numbers are unrelated to those of the others. `kGuiding`
    comes last, and only a device that holds a guiding field draws it.
  - `DrawUniform` and `DrawUniformPair`: the first uniform number of a
    domain, a `base::quantity::UniformNumber`, and the first two of them, a
    point of the unit square.
