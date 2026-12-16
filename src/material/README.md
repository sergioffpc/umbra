# material

How a surface's material looks to the devices. The module has two parts:

- The base color of a material network, the part of the light that a matte
  surface of that material sends back. The denoiser reads it as the albedo.
- The BSDF of the fallback material, which is an ideally matte surface. A CPU
  device shades every surface with it, in the base color of its material.

The base color is host code. Each device resolves it once per material, at
each commit, and looks it up by material id as it renders. The GPU module
builds `base_color.cc` in. The BSDF is header-only and single-source.

The module depends on `device` for the material networks that the render data
describe, on `sampling` for the densities of the directions a BSDF draws, and
on `spectrum`, `math` and `core`. See
`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`.

Public headers (`include/umbra/material/`):

- `base_color.h`: `BaseColorOf`, the base color of a material network,
  its surface's color input times its weight, and
  `kFallbackBaseColor`, the fallback material's 18% gray, for a network
  with no single value.
- `bsdf_sample.h`: `BsdfSample`, a direction that a BSDF draws for a path to
  go on in, with its value and its density at each wavelength. This file owns
  what sampling a BSDF means.
- `lambert.h`: `Lambert`, the BSDF of a matte surface, at the four wavelengths
  of a path. `Sample` draws a direction in proportion to its cosine, and
  `Density` gives the density it draws one with.
