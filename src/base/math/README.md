# math

`math` holds umbra's own math types. Points, vectors, directions and
normals carry the coordinate space they are in. Transforms carry the two
spaces they join. So three mistakes do not compile:

- a value used in the wrong space;
- a normal transformed as a vector;
- a cosine taken with a vector of any length.

`docs/adr/0063-points-vectors-and-transforms-carry-their-space.md` gives
the reasons. Imath is the framework underneath. Every operation forwards to
Imath's.

The module is header-only and single-source. Clang compiles it into the
CPU devices, and nvcc compiles it into the kernels of the GPU devices.
`math` depends only on Imath, `core` and `quantity`. Every module may
depend on `math`.

Public headers (`include/umbra/base/math/`):

- `spaces.h`: the coordinate spaces, as tags.
  - `World`, `Object`, `Camera`, `Light` and `Dome` are the spaces in
    three dimensions.
  - `Ndc` is the image of a projection.
  - `Screen`, `Raster`, `Lens` and `UnitSquare` are the planes of the
    camera and its samples.
- `values.h`: `Point`, `Vector` and `Normal`, over a space and a scalar,
  such as `Pointf<World>` and `Vectord<Object>`.
  - Their algebra: what adds to what, dot and cross products, lengths, and
    the points between two points.
  - Each type is laid out as the Imath type it stands for. Only
    `umbra::base::math` converts it, through `imath_internal::Access`.
- `direction.h`: `Direction`, a vector of unit length.
  - The normalization makes a direction, and also returns the length it
    divided by. A construction checked in debug builds makes one too.
  - The cosine is taken between directions and normals only.
  - `IsUnitLength` owns how near to 1 the length of a unit vector is.
  - `AboutAxis` turns a direction drawn about +Z to an axis.
- `ray.h`: `RayParameter`, how far along a ray a point lies, in lengths of
  the ray's direction. `DistanceAlong` and `ParameterAt` convert between it
  and meters, for a ray whose direction is a `Direction`.
- `reach.h`: `OffSurface` moves a point off its surface, so that a ray does
  not meet the surface it leaves. `Reach` says how large the numbers that
  placed the point are, in meters along each axis. That size bounds the
  rounding the offset must cover.
- `trigonometry.h`: `Sin`, `Cos` and `Acos`, which take and return
  `quantity::Radians`.
- `transform.h`: `Transform<From, To>`, an affine transform for row
  vectors.
  - A transform is made from its numbers row by row, or as a translation, a
    scale or Euler angles.
  - It carries a point, a vector, a direction (into a vector), a normal or
    a box of one space into the other.
  - It composes left to right, inverts, interpolates, and has a
    determinant.
  - `AreaScale` and `SteradianScale` are the factors by which it grows an
    area and a solid angle.
  - The file also holds the operations on Imath's own types that Imath has
    no function for. These are a point's affine image, a normal's image by
    the cofactor matrix, and a matrix's numbers row by row.
- `projection.h`: `Projection<From>`, a projective 4×4 transform into
  `Ndc`. It carries a point with the homogeneous divide. A transform
  composed with a projection is a projection.
- `plane.h`: `Point2` and `Vector2`, the two-dimensional values of a plane
  space, such as `Point2f<Screen>` and `Vector2f<Raster>`, and their
  algebra. In integers, `Point2i<Raster>` is a pixel's column and row, and
  `Vector2i<Raster>` a size in pixels.
- `box.h`: `Box`, an axis-aligned box of a space. A box is empty by
  default, and grows to hold points. The file also gives the point of a box
  closest to a point.
- `rotation.h`: `Rotation<From, To>`, a rotation held as a unit quaternion.
  It is made from its numbers, or from an axis and an angle. It gives its
  transform. The file also gives the slerp along the shortest arc.
- `decomposition.h`: the polar decomposition of a transform into a
  stretch, a rotation and a translation. It also gives the inverse, and the
  interpolation of stretches, for the motion blur of the delegate. It is
  host code.
- `scalar.h`: the scalar functions of Imath that umbra uses: `Lerp`,
  `Clamp` and `IsFinite`. `IsWithinUnit` says whether a number lies in
  [0, 1].
- `random.h`: `Random48`, Imath's 48-bit generator, for the scenes of the
  benchmarks. It is host code.

No module other than `math` and the bridges of `bridge` names Imath.
`checks/imath.py` fails a file that does. `forge lint` and the pre-commit
hook run it. `docs/adr/0067-the-rest-of-imath-carries-its-space.md` gives
the reasons.
