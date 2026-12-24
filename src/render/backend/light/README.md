# light

The `light` module holds the lights of a scene, as a device uses them. There
are four kinds. A shape is a sphere, a rect, a disk or a cylinder. A point is a
sphere shrunk to its center. A distant light, such as the sun, and a dome, such
as the sky, are treated as infinitely far. The module answers four questions
about each light:

1. Where does a ray meet the shape?
2. How is a point drawn on the shape, or a direction toward the light, at
   random?
3. What light does an instance of the light emit, and how often is it chosen
   among all of them?
4. What does a ray that leaves the scene see?

The code is single-source: the CPU and the GPU devices share it. A CPU device
intersects the shapes through Embree's user geometry
(`umbra::base::bridge::embree`). A GPU device intersects them through an
OptiX intersection program. Host code in `emitter.cc` makes the table of
emitters, and a device runs it at each commit.

The module depends on `prim`, for the lights that the render data describe.
It also depends on `density`, `spectrum`, `colorimetry`, `math`, `quantity`
and `core`. See
`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`.

Public headers (`include/umbra/render/backend/light/`):

- `light_shapes.h`: `LightShape` is a light's shape as a device holds it, and
  `ShapeOf` makes it. `BoundsOf` is the box around the shape. `Intersect`
  finds where a `ShapeRay` first meets the shape: a `ShapeHit`, or `kNoHit`.
- `shape_sampling.h`: `SampleShape` draws a point uniformly over a shape's
  surface: every part is as likely as any other. It gives the point's normal,
  and its density per square meter: how thickly such points fall. `AreaOf` is
  the surface's area. `HasArea` says whether a point can be drawn on it.
  `NormalAt` is the normal of the side that emits, at a point of the surface.
- `emitter.h`: `Emitter` is one instance of a light, of one `EmitterKind`, as
  the hot path reads it. `AddEmitters` and `FinishEmitters` make the
  `EmitterTable`, where a more powerful emitter is chosen more often. An
  `EmitterIndex` names an emitter of the table, and a `PlacementIndex` and a
  `PlacementCount` its placements.
  `SphereAround` gives the `SceneSphere` that sizes the power of an infinite
  emitter. `PlacementAt` is where an emitter is at a time of the shutter.
  `RadianceOf` is what the emitter sends along a direction. This file owns a
  light's radiance and its power.
- `infinite_lights.h`: `SampleInfinite` draws a direction toward a distant
  light or a dome, and `InfiniteDensity` is its density. `InfiniteRadiance`
  is what the light sends along a direction. `BeyondScene` is where a shadow
  ray toward it ends.
- `light_sampling.h`: `SampleLight` chooses a light for a point, and draws a
  point on it or a direction toward it. It returns the light sent and the
  density of its direction, with the choice included. A light that lies in one
  direction only has no density, and the sample holds a delta instead.
  `DensityOf` is the density for a point that a ray met on a light.
  `DensityToward` is the density for a ray that left the scene toward an
  infinite emitter.
  `InfiniteEmissionOf` is what that ray sees. Multiple importance sampling
  weighs the ray by these densities.

The module's tests are in `tests/render/backend/light/`.
