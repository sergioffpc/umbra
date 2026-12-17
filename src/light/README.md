# light

The `light` module holds the lights that have a shape: sphere, rect, disk and
cylinder. It answers three questions about each light, in the light's own
space:

1. Where does a ray meet the shape?
2. How is a point drawn on the shape at random?
3. What light does an instance of the light emit, and how often is it chosen
   among all of them?

The code is single-source: the CPU and the GPU devices share it. A CPU device
intersects the shapes through Embree's user geometry (`umbra::ext::embree`).
A GPU device intersects them through an OptiX intersection program. Host code
in `emitter.cc` makes the table of emitters, and a device runs it at each
commit.

The module depends on `device`, for the lights that the render data describe.
It also depends on `sampling`, `spectrum`, `math` and `core`. See
`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`.

Public headers (`include/umbra/light/`):

- `light_shapes.h`: `LightShape` is a light's shape as a device holds it, and
  `ShapeOf` makes it. `BoundsOf` is the box around the shape. `Intersect`
  finds where a `ShapeRay` first meets the shape: a `ShapeHit`, or `kNoHit`.
- `shape_sampling.h`: `SampleShape` draws a point uniformly over a shape's
  surface, with its normal and its density per square meter. `AreaOf` is the
  surface's area. `HasArea` says whether a point can be drawn on it.
  `NormalAt` is the normal of the side that emits, at a point of the surface.
- `emitter.h`: `Emitter` is one instance of a light, as the hot path reads it.
  `AddEmitters` and `FinishEmitters` make the `EmitterTable`, where a more
  powerful emitter is chosen more often. `PlacementAt` is where an emitter is
  at a time of the shutter. `RadianceOf` is what the emitter sends along a
  direction. This file owns a light's radiance and its power.
- `light_sampling.h`: `SampleLight` chooses a light for a point and draws a
  point on it. It returns the light sent and the density of its direction,
  with the choice included. `DensityOf` is that density for a point that a ray
  met on a light. Multiple importance sampling weighs the ray by it.

The module's tests are in `tests/light/`.
