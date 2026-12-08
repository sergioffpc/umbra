# Colors may be spectra, and render vars choose a response

This decision revises docs/adr/0007-spectral-rendering-from-acescg.md at
both of its ends: where every color is ACEScg RGB, and where the film
accumulates CIE XYZ through the CIE 1931 observer.

It is decided and not built: every color is ACEScg RGB, and the integrator
is a placeholder that shades no light (README, "Status").

umbra transports light as spectra, but ADR 0007 fixes the two ends of that
transport to RGB: every color a stage gives is uplifted from ACEScg to a
smooth spectrum, and every spectral sample is reduced to what a human eye
sees. Some spectra are not smooth, and some images are not for an eye:

- A conductor's color comes from its complex index of refraction, η(λ) and
  k(λ), measured for gold, copper, silver and aluminium; a glass's index
  varies with the wavelength (a Sellmeier fit, a catalogue glass such as
  BK7); a fluorescent tube or an LED emits in narrow spikes. No smooth
  spectrum uplifted from RGB reproduces them (#614).
- CG that is composited into a plate should respond to light as the camera
  that shot the plate did, through its measured sensitivity curves: two
  colors a human eye sees alike can differ to a camera, and the reverse
  (#596).
- An image checked against measurements, or converted later under another
  observer or camera, needs the radiance by wavelength, not its reduction to
  three numbers (#615).

## The decision

- **A color may be a spectrum.** Where the render data holds a color, it may
  hold a spectrum instead of ACEScg RGB: one named from a table umbra ships with
  (measured metals and glasses, the CIE standard illuminants), or one the
  stage tabulates. A spectrum is not uplifted; it keeps the spectral kind
  the field gives any color (reflectance, unbounded, illuminant), and the
  blackbody of a `colorTemperature` becomes one case of it. A color given
  as RGB is uplifted as before.
- **Each render var chooses its spectral response.** The film reduces a
  var's spectral samples through the response the var names:
  - the CIE 1931 2° observer, into CIE XYZ, written as ACEScg tagged with
    its `chromaticities`: the default, and ADR 0007's case;
  - a camera's measured sensitivity curves, into that camera's RGB;
  - wavelength bands, N over a range, each band a channel of its own,
    written in the spectral OpenEXR layout of Fichet, Pacanowski and Wilkie
    (2021), "An OpenEXR Layout for Spectral Images", JCGT 10(3).
- **Every response is a mean over samples.** A band that a sample's
  wavelengths miss receives zero from that sample, and the band's estimate
  stays the plain mean of its samples. So every response folds as any var
  does, weighted by passes
  (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md,
  docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md).

How a stage names a spectrum or a response, which spectra and cameras ship
with umbra and from what published data, and how many bands a var may ask
for, are the issues' to settle (#614, #596, #615). UsdLux, UsdPreviewSurface,
OpenPBR and MaterialX have no attribute that holds a spectrum, so they will
be umbra's own.

## Consequences

- ADR 0007's reference color space stays: RGB colors and texels are still
  ACEScg, and the uplift table is still built for its gamut. A spectrum is
  a second way to give a color, not a replacement.
- OSL shaders and MaterialX networks still shade in RGB. A spectrum reaches
  a closure through umbra's own inputs, not through a shader's colors.
- A band var costs a float per band per pixel on every device and in the
  checkpoint; 16 bands is five times an RGB var.
- Few tools read the spectral OpenEXR layout as color: Nuke and tev show its
  bands as separate channels. A band var is for validation and later
  conversion, beside the color var a pipeline composites.
- An image rendered through a camera's curves is that camera's RGB, not
  ACEScg; how it is tagged, and how it meets the color pipeline of the
  plate, is #596's to settle.
