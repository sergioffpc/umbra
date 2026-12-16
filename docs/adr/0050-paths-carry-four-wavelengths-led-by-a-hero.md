# Paths carry four wavelengths, led by a hero

Revised by docs/adr/0068-densities-are-typed-by-their-measure.md: the
spectral MIS takes the densities of the four wavelengths as one typed
value, of one measure, and returns a weight per wavelength.

This decision revises docs/adr/0007-spectral-rendering-from-acescg.md,
which decides that light is transported as spectra, sampled per
wavelength, and leaves open how many wavelengths a path carries and how
they are weighted.

This decision was revised for the indirect light (#884): its weights are
settled below. The spectral MIS weighs the densities of a whole path,
through ratios a path carries.

It is built in part. A path carries its four wavelengths, and the film
receives them reduced to CIE XYZ, on every device. A CPU device weighs the
four by the spectral multiple importance sampling, along the whole path
(#884). The dispersive event is decided and not built.

A path that carries one wavelength estimates one point of the spectrum per
sample: a pixel's color then converges far more slowly than its brightness,
and the image shows color noise. Carrying several wavelengths along the
same path reuses its directions for all of them. Hero wavelength spectral
sampling (Wilkie, Nawaz, Droske, Weidlich and Hanika, EGSR 2014) does so,
and Wētā FX's Manuka renders with it.

How many wavelengths a path carries is the type of a path's throughput and
radiance in every stage of the integrator: the wavefront's path state,
closures, the film's accumulation and the conversion to XYZ. It is decided
before the path tracer is built (#102), not changed after.

## The decision

- **The visible range is 360 nm to 830 nm**, the one the CIE tabulates its
  observers over: no light the observer sees is left out.
- **Four wavelengths per path.** The hero wavelength is sampled per path,
  uniformly over the visible range, from a domain of the sampler of its
  own; the other three sit at fixed offsets of a quarter of the visible
  range from it, wrapping around the range, so each is uniform too. Four
  fill a SIMD register of four floats on the CPU and a `float4` on the GPU.
- **Spectral multiple importance sampling.** Every direction a path samples
  is sampled for the hero wavelength, and each of the four wavelengths is
  weighted by the balance heuristic over the densities the four would have
  given the whole path (#586). The weights:
  - The density of a path is the mean over the four wavelengths of the
    product of their densities at its vertices.
  - A path carries, per wavelength, the ratio rₖ of that product to the
    hero's, a number without unit
    (docs/adr/0068-densities-are-typed-by-their-measure.md, rule 3).
  - The throughput divides by the hero's density at each vertex, and the
    light a path gathers by the mean of the ratios.
  - At a vertex, the weight of multiple importance sampling compares the
    densities of each strategy mixed by the ratios: (1/4) Σₖ rₖ p(x | λₖ).
    At the first vertex every rₖ is 1, and the weight is the balance
    heuristic over the eight densities.
- **A dispersive event keeps the hero.** Where a path's direction depends
  on its wavelength, at the refraction of a glass whose index varies with
  it (#595), the path keeps only the hero wavelength from there on, with
  the others' contributions set to zero.
- **The film receives four wavelengths per sample**, each reduced through
  the var's response
  (docs/adr/0045-colors-may-be-spectra-and-vars-choose-a-response.md).

## Consequences

- Spectra, throughputs and radiances are one type of four floats, shared
  by the CPU and CUDA stages.
- Color noise falls well below that of one wavelength per path; a path
  that disperses falls back to one wavelength from its dispersive event
  on.
- The range's ends excite the observer little, so a uniform hero spends
  part of its samples where they count for little. A density close to the
  observer's response would leave less color noise; it would change the
  hero's density alone, which every estimate already divides by, and is
  left to a later change.
- The spectral MIS's weights were settled with the integrator (#884), as
  above. #586 is done by #102.
