# spectrum

Light by its wavelengths. umbra follows light as a spectrum: how much of it
there is at each wavelength. Scenes hold colors, and images do too. This module
is the way between the two:

1. It draws the four wavelengths that a path carries its light at
   (`docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md`).
2. It turns the color of a surface or a lamp into a spectrum, at those
   wavelengths (`docs/adr/0007-spectral-rendering-from-acescg.md`).
3. It turns the light that reaches the camera back into a color, through the
   curves of an average eye.

The module is single-source. clang compiles its headers into the CPU
devices, and nvcc into the GPU devices' kernels
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).
It depends on five modules:

- `core`, `quantity` and `math`.
- `density`, whose types say how likely each wavelength was to be drawn.
- `colorimetry`, whose colors the module reads and gives.

The module knows nothing of cameras, surfaces or films. A color does not say
whether it is a share of light or light itself, so the caller says which.

Public headers (`include/umbra/render/backend/spectrum/`):

- `wavelengths.h`: `SampleWavelengths` draws the hero wavelength of a path
  and the three that follow it, as `PathWavelengths`, with the density of
  each. The file also gives the visible range.
- `sampled_spectrum.h`: `SampledSpectrum`, light, or a share of light, at
  a path's four wavelengths. The file explains what a spectrum is.
- `observer.h`: `ToXyz` gives what the CIE 1931 2° observer sees of a path's
  light. `WhiteAt` gives the daylight that looks like ACEScg's white. The
  file explains the theory of both.
- `uplift.h`: `Uplift` gives the spectrum of an ACEScg color. A
  `SpectralKind` says what the color measures. `ReflectanceOf` gives the
  `SigmoidPolynomial` that looks like a color. The file explains the theory
  of the uplift.
- `blackbody.h`: `TintAt`, the spectrum by which a color temperature tints a
  light. `BlackbodyOf` prepares it, once per light.
- `spectral_tables.h`: `SpectralTables`, the tables that `observer.h` and
  `uplift.h` read. `InitializeSpectralTables` fills a device's copy of them.

The build computes the tables. Its own program, `umbra_make_spectral_tables`,
takes a few seconds:

1. It reads the CIE's curves: how an eye responds to each wavelength, and what
   daylight is made of (`cie_data.h`).
2. It finds the daylight that looks like ACEScg's white (`observer_table.h`).
3. It searches for the spectrum of each color of a grid (`uplift_solver.h`).
4. It writes 1.1 MiB. A generated source embeds them in umbra and in the GPU
   module.

Its tests are in `tests/render/backend/spectrum/`.
