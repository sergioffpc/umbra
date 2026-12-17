# sampling

The Monte Carlo sampling every device draws its samples from. It is
OpenQMC's progressive multi-jittered (0,2) sequences, with blue noise
between pixels, behind one alias. This module explains Monte Carlo
estimation, the estimator, importance sampling, stratification and
quasi-Monte Carlo points. Every other module that samples points to it for
that theory.

The module also holds the densities that samples are drawn with. Each
density is typed by its measure, what it is per unit of, and by its
coordinate space. So adding, comparing or weighing two densities that mean
different things does not compile
(`docs/adr/0068-densities-are-typed-by-their-measure.md`).

The module is header-only and single-source. clang compiles it into the CPU
devices, and nvcc into the GPU devices' kernels. It depends on `core`,
`math` and OpenQMC only. It knows nothing of cameras, films or devices: the
caller decides what each sample is for
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).

Public headers (`include/umbra/sampling/`):

- `sampler.h`:
  - `Sampler`: the sampler of one sample of one pixel at one frame.
  - `SamplerNumber`: the checked conversion of a frame's or a pass's number
    into the one a `Sampler` takes.
  - `kSamplerCacheSize` and `InitializeSamplerCache`: the tables each
    device initializes once, in its own memory.
  - `SampleDomain`: the domains a path's samples are drawn in. Each
    domain gives its quantity a pattern independent of the others.
- `density.h`:
  - `SolidAngleDensity<Space>`, `AreaDensity<Space>` and
    `WavelengthDensity`: the densities per steradian, per square meter and
    per nanometer.
  - `Probability`: the probability of a discrete choice. A probability
    times a density is a density of the same kind.
  - `ToSolidAngle`: the one conversion between measures. It takes a point
    on a light to the direction the light is seen in.
  - `ToSpace`: carries a density through a transform.
- `discrete_choice.h`:
  - `Choose`: draws one element of a finite set, a heavier one more often,
    and returns its probability.
  - `CumulativeOf`: makes the table `Choose` reads.
- `spectral_density.h`:
  - `SpectralDensity`: the densities the four wavelengths of a path give
    one sample, and their mean. The sample's contribution is divided by
    that mean.
  - `SpectralWeight`: a weight for each wavelength.
- `sampled_density.h`: `SampledDensity`, what a strategy returns. It holds
  the four densities or a `Delta`, which has none, and is read only by
  handling both.
- `hero_ratios.h`: `HeroRatios`, the ratio for each wavelength between two
  densities. One is the density a path would have with that wavelength as
  its hero. The other is the density the path has. A path carries the
  ratios from vertex to vertex, so the densities of its four wavelengths
  stay unbiased over the whole path. This file owns that theory.
- `mis_weight.h`: `MisWeight`, the weight of multiple importance sampling by
  the balance heuristic. It counts the ratios of the path before the
  sample. The file owns the theory of the weight.
