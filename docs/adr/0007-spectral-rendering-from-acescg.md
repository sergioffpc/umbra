# umbra renders spectrally from ACEScg inputs

It is revised by
docs/adr/0045-colors-may-be-spectra-and-vars-choose-a-response.md. Under
ADR 0045, a color may be given as a spectrum instead of ACEScg RGB. Each
render var chooses the spectral response the film reduces its samples
through. The CIE 1931 observer is the default.

It is revised by docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md.
Under ADR 0050, a path carries four wavelengths: a hero and three at fixed
offsets. Spectral multiple importance sampling weights them.

These parts of this decision are built:

- The reference color space. The render delegate converts every color value
  to ACEScg through OpenColorIO as it syncs the value. A texture keeps its
  file and the name of its color space.
- The uplift, from a table computed as umbra builds.
- The film's CIE XYZ, and the images' `chromaticities`.
- The light a CPU device transports. The device multiplies the spectrum of a
  light, its blackbody included, by the spectrum of each surface's base
  color a path meets. It does so at the path's wavelengths.

The rest is decided and not built. No closure but the fallback material's is
uplifted, and nothing reads a texel. A color is held with no spectral kind
of its own. The field that holds the color names its kind: an emission's
color, for example, is of the illuminant kind.

umbra transports light as spectra, sampled per wavelength, rather than as
three RGB channels. Light sources and surfaces then interact through their
spectra. Scenes, however, are authored in RGB, in many color spaces.

ACEScg is the reference color space of the Scene. Every color value is
converted to ACEScg when the scene loads. A texture keeps its file and its
color space, and the renderer converts its texels to ACEScg as it reads
them. OpenColorIO converts both. It uses its built-in
`ocio://cg-config-latest` configuration, or the configuration `$OCIO` names.
ACEScg is wide enough for the colors scenes are authored in.

The Scene keeps each color as ACEScg RGB with its spectral kind:

- reflectance, bounded by 1, as an albedo;
- unbounded, as a scattering coefficient;
- illuminant, as an emission.

The renderer uplifts the color to a spectrum with the sigmoid polynomials of
Jakob and Hanika (2019). They give a smooth spectrum per RGB color, from one
precomputed table for the ACEScg gamut. The kind chooses how the uplifted
spectrum is scaled. A `UsdLux` `colorTemperature` is a blackbody spectrum,
not an RGB color.

The kind applies to the colors outside material networks, such as a
light's. A network's colors have no kind: a color can reach a closure
through any number of nodes. The closure gives the color its kind when the
integrator evaluates it. An emission is illuminant, a BSDF's albedo is
reflectance, and a medium's coefficients are unbounded.

OSL shaders and MaterialX networks shade in RGB, as they are written. The
closures they return are uplifted per wavelength when the integrator
evaluates them.

The film accumulates the spectral samples into CIE XYZ, with the CIE 1931 2°
observer. It writes ACEScg OpenEXR images, tagged with their
`chromaticities`.

## Consequences

- The integrator works in one color space. Every color it reads, from the
  Scene or from a texture, is ACEScg.
- The uplift table is umbra's own data, built for the ACEScg gamut. A
  different reference space would need a new table.
