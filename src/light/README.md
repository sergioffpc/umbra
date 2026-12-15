# light

The lights as rays meet them: the shapes of the lights that have one
(sphere, rect, disk and cylinder), in the light's own space, their bounds
and where a ray first meets them.

Header-only and single-source: the CPU devices, through Embree's user
geometry (`umbra::ext::embree`), and the GPU devices, through an OptiX
intersection program, intersect them with the same code. It depends on
`device`, for the lights the render data describe, and on `math` and
`core` (`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).

Public headers (`include/umbra/light/`):

- `light_shapes.h`: `LightShape` and `ShapeOf`, a light's shape as a
  device holds it; `BoundsOf`, the box that bounds it; and `Intersect`,
  where a `ShapeRay` first meets it, its point, vector and normal typed by
  the light's space and how far along the ray by its parameter, as a
  `ShapeHit`, or `kNoHit`.
