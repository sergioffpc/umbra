# Paths carry four wavelengths, led by a hero

Revised by docs/adr/0068-densities-are-typed-by-their-measure.md: the
spectral MIS takes the densities of the four wavelengths as one typed
value, of one measure, and returns a weight per wavelength.

This decision revises docs/adr/0007-spectral-rendering-from-acescg.md,
which decides that light is transported as spectra, sampled per
wavelength, and leaves open how many wavelengths a path carries and how
they are weighted.

It is built in part. A path carries its four wavelengths, and the film
receives them reduced to CIE XYZ, on every device. The spectral multiple
importance sampling and the dispersive event are decided and not built,
since the integrator is a placeholder that shades no light (README,
"Status"): its paths have one vertex, whose direction no wavelength
changes.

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
  given that direction (#586).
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
- The spectral MIS's exact weights are #102's to settle with the
  integrator. #586 is done by #102.
