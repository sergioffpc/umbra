# spectrum

Light by its wavelengths: the four a path carries, what a color's spectrum
is at them, and what color they make
(`docs/adr/0007-spectral-rendering-from-acescg.md`,
`docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md`).

Single-source: clang compiles its headers into the CPU devices and nvcc into
the GPU devices' kernels
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).
It depends on `core`, `math`, `sampling`, which types the densities its
wavelengths are drawn with, and `device`, whose colors it reads and gives. It
knows nothing of cameras, surfaces or films: which quantity is of which kind
is its caller's.

Public headers (`include/umbra/spectrum/`):

- `wavelengths.h`: `SampleWavelengths`, the hero wavelength of a path and the
  three that follow it, as `PathWavelengths`, with the density of each; and
  the visible range.
- `sampled_spectrum.h`: `SampledSpectrum`, a throughput or a radiance at a
  path's four wavelengths.
- `observer.h`: `ToXyz`, what the CIE 1931 2° observer sees of a path's
  light; `WhiteAt`, the daylight that looks like ACEScg's white; and the
  theory of both.
- `uplift.h`: `Uplift`, the spectrum of an ACEScg color as a `SpectralKind`
  of quantity; `ReflectanceOf`, the `SigmoidPolynomial` that looks like a
  color; and the theory of the uplift.
- `blackbody.h`: `TintAt`, the spectrum by which a color temperature tints a
  light. `BlackbodyOf` prepares it, once per light.
- `spectral_tables.h`: `SpectralTables`, the tables the two read, and
  `InitializeSpectralTables`, which fills a device's copy of them.

The tables are computed as umbra builds. `umbra_make_spectral_tables`, a
program of the build's own, reads the CIE's curves (`cie_data.h`), solves for
the daylight (`observer_table.h`) and for the uplift's polynomials
(`uplift_solver.h`), in a few seconds, and writes 1.1 MiB, which a generated
source embeds in umbra and in the GPU module.

Its tests are in `tests/spectrum/`.
