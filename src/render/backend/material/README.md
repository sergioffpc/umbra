# material

The `material` module says how a surface's material looks to the devices. The
module has two parts:

- The base color of a material network. The base color is the share of the
  light that a matte surface of that material sends back. The denoiser reads
  it as the albedo.
- The BSDF of the fallback material, an ideally matte surface. Every device,
  CPU or GPU, shades every surface with this BSDF, in the base color of the
  surface's material.

The base color is host code. Each device resolves it once per material, at
each commit. The device then looks it up by material id as it renders. The GPU
module builds `base_color.cc` in. The BSDF is header-only and single-source.

The module depends on these modules:

- `prim`, for the material networks that the render data describe;
- `density`, for the densities of the directions that a BSDF draws;
- `spectrum`, `colorimetry`, `math`, `quantity` and `core`.

See `docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`.

Public headers (`include/umbra/render/backend/material/`):

- `base_color.h`: `BaseColorOf` gives the base color of a material network.
  The base color is the surface's color input times its weight.
  `kFallbackBaseColor` is the fallback material's 18% gray. A network with no
  single base color takes it.
- `bsdf_sample.h`: `BsdfSample` is a direction that a BSDF draws for a path to
  go on in. It holds the BSDF's value and the direction's density at each
  wavelength. This file owns what sampling a BSDF means.
- `lambert.h`: `Lambert` is the BSDF of a matte surface, at the four
  wavelengths of a path. `Sample` draws a direction in proportion to its
  cosine. `Density` gives the density with which `Sample` draws a direction.
