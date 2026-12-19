# colorimetry

The `colorimetry` module holds a color as three values, in ACEScg and in
CIE XYZ, and the step from one to the other
(`docs/adr/0007-spectral-rendering-from-acescg.md`). A color as a spectrum
is `spectrum`'s.

The module is header-only and single-source: the devices' kernels compile
it too. It depends on `core`. `prim` carries its colors in render data. The
render backend, `cpu` and `image` read and convert them.

Public headers (`include/umbra/base/colorimetry/`):

- `color.h`: a color in ACEScg, with or without an alpha. Render data
  carries every color as one
  (`include/umbra/contract/prim/render_data.h`).
- `colorimetry.h`: light in CIE XYZ, which the film holds, and the
  conversions between CIE XYZ and ACEScg. The header owns what a color's
  numbers mean: the standard observer, a chromaticity, and the primaries
  and the white of ACEScg.

The tests are in `tests/base/colorimetry/`.
