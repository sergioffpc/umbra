# spectrum

Light by its wavelengths. The module draws the four wavelengths that a path
carries. It gives a color's spectrum at them, and the color that they make
(`docs/adr/0007-spectral-rendering-from-acescg.md`,
`docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md`).

The module is single-source. clang compiles its headers into the CPU
devices, and nvcc into the GPU devices' kernels
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).
It depends on five modules:

- `core`, `quantity` and `math`.
- `density`, which types the densities that draw the wavelengths.
- `colorimetry`, whose colors the module reads and gives.

The module knows nothing of cameras, surfaces or films. Its caller decides
which kind each quantity is.

Public headers (`include/umbra/render/backend/spectrum/`):

- `wavelengths.h`: `SampleWavelengths` draws the hero wavelength of a path
  and the three that follow it, as `PathWavelengths`, with the density of
  each. The file also gives the visible range.
- `sampled_spectrum.h`: `SampledSpectrum`, a throughput or a radiance at a
  path's four wavelengths.
- `observer.h`: `ToXyz` gives what the CIE 1931 2° observer sees of a path's
  light. `WhiteAt` gives the daylight that looks like ACEScg's white. The
  file explains the theory of both.
- `uplift.h`: `Uplift` gives the spectrum of an ACEScg color as a
  `SpectralKind` of quantity. `ReflectanceOf` gives the `SigmoidPolynomial`
  that looks like a color. The file explains the theory of the uplift.
- `blackbody.h`: `TintAt`, the spectrum by which a color temperature tints a
  light. `BlackbodyOf` prepares it, once per light.
- `spectral_tables.h`: `SpectralTables`, the tables that `observer.h` and
  `uplift.h` read. `InitializeSpectralTables` fills a device's copy of them.

The build computes the tables. Its own program, `umbra_make_spectral_tables`,
takes a few seconds:

1. It reads the CIE's curves (`cie_data.h`).
2. It solves for the daylight (`observer_table.h`).
3. It solves for the uplift's polynomials (`uplift_solver.h`).
4. It writes 1.1 MiB. A generated source embeds them in umbra and in the GPU
   module.

Its tests are in `tests/render/backend/spectrum/`.
