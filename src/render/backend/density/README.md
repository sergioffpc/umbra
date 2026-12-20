# density

The densities that samples are drawn with, and the weights they give a
sample. Each density is typed by its measure, what it is per unit of, and by
its coordinate space. So adding, comparing or weighing two densities that
mean different things does not compile
(`docs/adr/0068-densities-are-typed-by-their-measure.md`).

The module is header-only and single-source. clang compiles it into the CPU
devices, and nvcc into the GPU devices' kernels. It depends on `core`,
`math` and `quantity` only. It knows nothing of cameras, films or devices: the caller
decides what each sample is for
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).

The module draws no sample points: `sampler` gives them, and owns the
theory of Monte Carlo estimation
(`include/umbra/render/backend/sampler/sampler.h`). `spectrum`, `light`,
`material` and `integrator` type their densities with this module.

Public headers (`include/umbra/render/backend/density/`):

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
    and returns its index and its probability. The caller names what the
    elements are, by the tag of their `Index`.
  - `CumulativeOf`: makes the table `Choose` reads.
  - `ProbabilityOf`: the probability with which `Choose` draws one element.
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

The tests are in `tests/render/backend/density/`.
