# material

What the devices make of a material network. Today that is its base color:
the reflectance of its diffuse lobe, which the placeholder integrator gives
each hit and the denoiser reads as the albedo.

Host code: each device resolves every material's base color once, at each
commit, and looks it up by material id as it renders; the GPU module builds
`base_color.cc` in. It depends on `device`, for the material networks the
render data describe, and on `core` (`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).

Public headers (`include/umbra/material/`):

- `base_color.h`: `BaseColorOf`, the base color of a material network,
  its surface's color input times its weight, and
  `kFallbackBaseColor`, the fallback material's 18% gray, for a network
  with no single value.
