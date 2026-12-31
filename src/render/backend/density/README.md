# density

A density says how likely a random sample is to fall around a place. An estimate
divides what each sample brings by its density, so a place that is drawn often
counts for less each time. This module holds the densities that samples are
drawn with, and the weights they give a sample.

A density is per unit of something: per square meter of a light, per steradian
of the directions around a point, or per nanometer of wavelength. That is its
measure. The type of a density says its measure and its coordinate space, so
adding, comparing or weighing two densities that mean different things does not
compile (`docs/adr/0068-densities-are-typed-by-their-measure.md`).

The module is header-only and single-source: clang compiles it into the CPU
devices, and nvcc into the GPU devices' kernels
(`include/umbra/base/core/single_source.h`). It depends on `core`, `math` and
`quantity` only. It knows nothing of cameras, films or devices: the caller
decides what each sample is for
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).

The module draws no random numbers. `sampler` gives them, and explains why a
render needs them (`include/umbra/render/backend/sampler/sampler.h`).
`spectrum`, `light`, `material` and `integrator` type their densities with this
module.

A newcomer starts with `density.h`. Public headers
(`include/umbra/render/backend/density/`):

- `density.h` explains random draws, densities, expected values, measures and
  solid angles.
  - `SolidAngleDensity<Space>`, `AreaDensity<Space>` and
    `WavelengthDensity`: the densities per steradian, per square meter and
    per nanometer.
  - `Probability`: the probability of a choice from a finite set. A
    probability times a density is a density of the same kind.
  - `ToSolidAngle`: the one conversion between measures. It takes the density
    of a point on a light to that of the direction the light is seen in.
  - `ToSpace`: carries a density through a transform.
- `discrete_choice.h` explains probability and inversion, which turns a number
  spread evenly from 0 to 1 into a choice that favors heavier elements.
  - `Choose`: draws one element of a finite set, a heavier one more often,
    and returns its index and its probability. The caller names what the
    elements are, by the tag of their `Index`.
  - `CumulativeOf`: makes the table `Choose` reads.
  - `ProbabilityOf`: the probability with which `Choose` draws one element.
- `sampled_density.h` explains the delta, which a strategy has when it can draw
  one sample only, such as the direction to a point light.
  - `SampledDensity`: what a strategy returns, the four densities of a sample
    or a `Delta`. It is read only by handling both.
- `spectral_density.h` explains why one sample has four densities, one per
  wavelength of its path.
  - `SpectralDensity`: the four densities, and their mean, by which the
    sample's contribution is divided.
  - `SpectralWeight`: a weight for each wavelength.
- `mis_weight.h` explains multiple importance sampling, which joins the samples
  of two strategies, and fireflies.
  - `MisWeight`: the weight of a sample by the balance heuristic. It counts
    the hero ratios of the path before the sample.
- `hero_ratios.h` explains how a whole path is divided by its density, when one
  wavelength, the hero, draws all of it.
  - `HeroRatios`: for each wavelength, the density the path would have with
    that wavelength as its hero, over the density it has. A path carries the
    ratios from vertex to vertex.

The tests are in `tests/render/backend/density/`.
