# sampling

The Monte Carlo sampling every device draws its samples from: OpenQMC's
progressive multi-jittered (0,2) sequences with blue noise between pixels,
behind one alias. It is where umbra explains Monte Carlo estimation, the
estimator, importance sampling, stratification and quasi-Monte Carlo
points, for every module that samples to point at.

And the densities samples are drawn with, typed by what they are per unit
of and by their coordinate space, so that adding, comparing or weighing two
densities that mean different things does not compile
(`docs/adr/0068-densities-are-typed-by-their-measure.md`).

Header-only and single-source: clang compiles it into the CPU devices and
nvcc into the GPU devices' kernels. It depends on `core`, `math` and
OpenQMC only, and knows nothing of cameras, films or devices: what each sample is
for is its caller's (`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).

Public headers (`include/umbra/sampling/`):

- `sampler.h`: `Sampler`, the sampler of one sample of one pixel at one
  frame; `SamplerNumber`, the checked conversion of a frame's or a pass's
  number into the one it takes; `kSamplerCacheSize` and
  `InitializeSamplerCache`, the tables each device initializes once, in its
  own memory; and `SampleDomain`, the domains a path's first samples are
  drawn in, each a pattern independent of the others'.
- `density.h`: `SolidAngleDensity<Space>`, `AreaDensity<Space>` and
  `WavelengthDensity`, the densities per steradian, per square meter and
  per nanometer; `Probability`, that of a discrete choice, which times a
  density is a density of the same kind; `ToSolidAngle`, the one conversion
  between measures, from a point on a light to the direction it is seen in;
  and `ToSpace`, which carries a density through a transform.
- `discrete_choice.h`: `Choose` draws one element of a finite set, a heavier
  one more often, and returns its probability. `CumulativeOf` makes the table
  it reads.
- `spectral_density.h`: `SpectralDensity`, the densities the four
  wavelengths of a path give one sample, and their mean, which the sample's
  contribution is divided by; and `SpectralWeight`, a weight for each.
- `sampled_density.h`: `SampledDensity`, what a strategy returns: the four
  densities or a `Delta`, which has none, read only by handling both.
- `hero_ratios.h`: `HeroRatios`, the ratio per wavelength between the
  density a path would have had with that wavelength as its hero and the
  density it has. A path carries them from vertex to vertex, so that the
  densities of its four wavelengths stay unbiased over the whole path. This
  file owns that theory.
- `mis_weight.h`: `MisWeight`, the weight of multiple importance sampling,
  by the balance heuristic, with the ratios of the path before the sample,
  and the theory of it.
