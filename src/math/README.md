# math

umbra's own math types: points, vectors, directions and normals typed by
the coordinate space they are in, and transforms typed by the spaces they
join, so that a value used in the wrong space, a normal transformed as a
vector, or a cosine taken with a vector of any length, does not compile
(see
`docs/adr/0063-points-vectors-and-transforms-carry-their-space.md`).
Imath is the framework underneath: every operation forwards to Imath's.

Header-only and single-source: clang compiles it into the CPU devices and
nvcc into the GPU devices' kernels. It depends on Imath and `core` only, and
every module may depend on it.

Public headers (`include/umbra/math/`):

- `spaces.h`: the coordinate spaces, as tags: `World`, `Object`, `Camera`,
  `Light` and `Dome` in three dimensions; `Ndc`, the image of a
  projection; and the planes of the camera and its samples, `Screen`,
  `Raster`, `Lens` and `UnitSquare`.
- `values.h`: `Point`, `Vector` and `Normal`, over a space and a scalar
  (`Pointf<World>`, `Vectord<Object>`), and their algebra: what adds to
  what, dot and cross products, lengths, and the points between two
  points. Each is laid out as the Imath type it stands for; only
  `umbra::math` converts it, through `imath_internal::Access`.
- `direction.h`: `Direction`, a vector of unit length, made by the
  normalization, which gives the length it divided by too, or by a
  construction checked in debug builds; the cosine, between directions and
  normals only; and `IsUnitLength`, which owns how near to 1 the length of a
  unit vector is.
- `ray.h`: `RayParameter`, how far along a ray a point lies, in lengths of
  the ray's direction; and `DistanceAlong` and `ParameterAt`, between it and
  meters, for a ray whose direction is a `Direction`.
- `reach.h`: `OffSurface`, which moves a point off its surface, so that a ray
  does not meet the surface it leaves. `Reach` says how large the numbers are
  that placed the point, which bounds the rounding the offset must cover.
- `trigonometry.h`: `Sin`, `Cos` and `Acos`, which take and give
  `core::Radians`.
- `transform.h`: `Transform<From, To>`, an affine transform for row
  vectors, made from its numbers row by row or as a translation, a scale or
  Euler angles, which carries a point, a vector, a direction (into a
  vector), a normal or a box of one space into the other, composes left to
  right, inverts and interpolates, and has a determinant; `AreaScale` and
  `SteradianScale`, the factors it grows an area and a solid angle by; and
  the operations on Imath's own types that Imath has no function for: a
  point's affine image, a normal's image by the cofactor matrix, and a
  matrix's numbers row by row.
- `projection.h`: `Projection<From>`, a projective 4×4 into `Ndc`, which
  carries a point with the homogeneous divide; a transform composed with a
  projection is a projection.
- `plane.h`: `Point2` and `Vector2`, the two-dimensional values of a plane
  space (`Point2f<Screen>`, `Vector2f<Raster>`), and their algebra.
- `box.h`: `Box`, an axis-aligned box of a space, empty by default, that
  grows to hold points; and the point of a box closest to a point.
- `rotation.h`: `Rotation<From, To>`, a rotation held as a unit
  quaternion, made from its numbers or an axis and an angle, as a
  transform; and the slerp along the shortest arc.
- `decomposition.h`: the polar decomposition of a transform into a
  stretch, a rotation and a translation, its inverse, and the
  interpolation of stretches, for the motion blur of the delegate. Host
  code.
- `scalar.h`: the scalar functions of Imath that umbra uses: `Lerp`,
  `Clamp` and `IsFinite`; and `IsWithinUnit`, whether a number lies within
  [0, 1].
- `random.h`: `Random48`, Imath's 48-bit generator, for the benchmarks'
  scenes. Host code.

No module other than `math` and the bridges of `ext` names Imath:
`checks/imath.py`, run by `forge lint` and the pre-commit hook, fails a file
that does (see
`docs/adr/0067-the-rest-of-imath-carries-its-space.md`).
