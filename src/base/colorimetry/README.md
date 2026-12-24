# colorimetry

The `colorimetry` module holds a color as three numbers. umbra writes them in
two ways, and the module converts between the two
([ADR 0007](../../../docs/adr/0007-spectral-rendering-from-acescg.md)):

- ACEScg says how much to mix of a red, a green and a blue. Render data and
  images use it.
- CIE XYZ says what an average eye sees. The film, the memory that gathers the
  light of an image, uses it.

A color as a spectrum, with an amount of light for each wavelength, belongs to
the `spectrum` module.

The module is header-only and single-source: the devices' kernels compile
it too. It depends on `core`. `prim` carries its colors in render data. The
render backend, `cpu` and `image` read and convert them.

Public headers (`include/umbra/base/colorimetry/`):

- `color.h`: a color in ACEScg, with or without an alpha. Render data
  carries every color as one
  (`include/umbra/contract/prim/render_data.h`).
- `colorimetry.h`: a color in CIE XYZ, and the conversions between XYZ and
  ACEScg. The header explains why three numbers describe a color, what X, Y
  and Z are, what a chromaticity is, and what the primaries and the white of
  ACEScg fix.

The tests are in `tests/base/colorimetry/`.
