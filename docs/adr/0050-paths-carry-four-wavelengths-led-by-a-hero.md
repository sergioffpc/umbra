# Paths carry four wavelengths, led by a hero

Revised by docs/adr/0068-densities-are-typed-by-their-measure.md. Under ADR
0068, the spectral MIS takes the densities of the four wavelengths as one
typed value, of one measure. It returns a weight per wavelength.

This decision revises docs/adr/0007-spectral-rendering-from-acescg.md. ADR
0007 decides that light is transported as spectra, sampled per wavelength.
It leaves open how many wavelengths a path carries, and how they are
weighted.

This decision was revised for the indirect light (#884). The weights for it
are settled below. The spectral MIS weighs the densities of a whole path,
through ratios that a path carries.

It is built in part:

- A path carries its four wavelengths, on every device.
- The film receives them reduced to CIE XYZ, on every device.
- A CPU device weighs the four by the spectral multiple importance
  sampling, along the whole path (#884).
- The dispersive event is decided and not built.

A path that carries one wavelength estimates one point of the spectrum per
sample. A pixel's color then converges far more slowly than its
brightness, and the image shows color noise. Carrying several wavelengths
along the same path reuses its directions for all of them. Hero wavelength
spectral sampling (Wilkie, Nawaz, Droske, Weidlich and Hanika, EGSR 2014)
does so. Wētā FX's Manuka renders with it.

The number of wavelengths a path carries is part of the type of a path's
throughput and radiance. That type runs through every stage of the
integrator: the wavefront's path state, closures, the film's accumulation
and the conversion to XYZ. So the number is decided before the path tracer
is built (#102), not changed after.

## The decision

- **The visible range is 360 nm to 830 nm.** The CIE tabulates its
  observers over this range. So no light the observer sees is left out.
- **Four wavelengths per path.**
  - The hero wavelength is sampled per path, uniformly over the visible
    range. It comes from a domain of the sampler of its own.
  - The other three sit at fixed offsets from the hero, a quarter of the
    visible range apart. They wrap around the range, so each is uniform
    too.
  - Four fill a SIMD register of four floats on the CPU, and a `float4` on
    the GPU.
- **Spectral multiple importance sampling.** Every direction a path samples
  is sampled for the hero wavelength. Each of the four wavelengths is then
  weighted by the balance heuristic. The heuristic runs over the densities
  the four would have given the whole path (#586). The weights:
  - The density of a path is the mean, over the four wavelengths, of the
    product of their densities at its vertices.
  - A path carries, per wavelength, the ratio rₖ of that product to the
    hero's. The ratio is a number without unit
    (docs/adr/0068-densities-are-typed-by-their-measure.md, rule 3).
  - The throughput divides by the hero's density at each vertex. The light
    a path gathers divides by the mean of the ratios.
  - At a vertex, the weight of multiple importance sampling compares the
    densities of each strategy, mixed by the ratios:
    (1/4) Σₖ rₖ p(x | λₖ). At the first vertex, every rₖ is 1, and the
    weight is the balance heuristic over the eight densities.
- **A dispersive event keeps the hero.** At such an event, a path's
  direction depends on its wavelength. An example is the refraction of a
  glass whose index varies with the wavelength (#595). From there on, the
  path keeps only the hero wavelength. The others' contributions are set to
  zero.
- **The film receives four wavelengths per sample.** It reduces each
  through the var's response
  (docs/adr/0045-colors-may-be-spectra-and-vars-choose-a-response.md).

## Consequences

- Spectra, throughputs and radiances are one type of four floats. The CPU
  and CUDA stages share it.
- Color noise falls well below that of one wavelength per path. A path that
  disperses falls back to one wavelength from its dispersive event on.
- The range's ends excite the observer little. So a uniform hero spends
  part of its samples where they count for little. A density close to the
  observer's response would leave less color noise. It would change the
  hero's density alone, which every estimate already divides by. It is
  left to a later change.
- The spectral MIS's weights were settled with the integrator (#884), as
  above. #102 does #586.
