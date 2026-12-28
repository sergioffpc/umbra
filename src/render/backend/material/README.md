# material

The `material` module tells the devices how a surface scatters light. It has two
parts:

- The base color of a material: the share of the red, green and blue light that
  a matte surface of that material sends back. A matte surface has no shine, and
  looks equally bright from every side. The denoiser reads the base color as the
  albedo.
- The BSDF of a matte surface, which is the BSDF of the fallback material. A
  BSDF says how much of the light that arrives from one direction leaves in
  another. Every device, CPU or GPU, shades every surface with this BSDF, in the
  base color of the surface's material.

The two run at different times. The base color is host code, which runs on the
CPU. Each device resolves it at a commit, once per material, and looks it up by
material id as it renders. The GPU module builds `base_color.cc` in. The BSDF
runs at every surface that a path meets. It is header-only and single-source:
the same code is compiled for the CPU and for the GPU
([ADR 0066](../../../../docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md)).

The module depends on these modules:

- `prim`, for the material networks that the render data describe;
- `density`, for the densities of the directions that a BSDF draws;
- `spectrum`, `colorimetry`, `math`, `quantity` and `core`.

Public headers (`include/umbra/render/backend/material/`):

- `base_color.h`: `BaseColorOf` gives the base color of a material network: the
  surface's color input times its weight. `kFallbackBaseColor` is the fallback
  material's 18% gray, which a network with no single base color takes.
- `bsdf_sample.h`: `BsdfSample` is a direction that a BSDF draws for a path to
  go on along. It also holds the BSDF's value, the cosine, and the direction's
  density at each wavelength. This file owns what sampling a BSDF is.
- `lambert.h`: `Lambert` is the BSDF of a matte surface, at the four wavelengths
  of a path. `Sample` draws a direction, more often near the normal than near
  the surface. `Density` gives the density with which `Sample` draws a
  direction. `HasDeltaLobe` says that it has no delta lobe, so a guiding field
  may guide its bounces. This file owns what a matte surface is.
