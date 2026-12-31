# math

`math` holds the types that umbra computes geometry with: where things
are, which way they face, and how they move from one place to another.

To someone new to these ideas, four files teach them, in this order:

1. `spaces.h`: how three numbers name a place, and why one place has other
   numbers in another coordinate space.
2. `values.h`: what a point, a vector and a normal are.
3. `direction.h`: how to find the angle between two directions.
4. `transform.h`: how a value is carried from one space to another.

A place, a move and a facing are all three numbers, and three numbers do not
say what they mean. So the types say it. Points, vectors, directions and
normals carry the coordinate space they are in. Transforms carry the two
spaces they join. Three mistakes then do not compile:

- a value used in the wrong space;
- a normal carried by a transform as if it were a vector;
- the cosine of an angle taken with a vector whose length is not 1.

`docs/adr/0063-points-vectors-and-transforms-carry-their-space.md` gives
the reasons. Imath is the library underneath. Every operation that Imath
has forwards to Imath's.

The module is header-only and single-source
(`include/umbra/base/core/single_source.h`). Clang compiles it into the
CPU devices, and nvcc compiles it into the kernels of the GPU devices.
`math` depends only on Imath, `core` and `quantity`. Every module may
depend on `math`.

Public headers (`include/umbra/base/math/`):

- `spaces.h`: the coordinate spaces, as tags.
  - `World`, `Object`, `Camera`, `Light` and `Dome` are the spaces in
    three dimensions.
  - `Ndc` is the image as a projection gives it, from 0 to 1 on each axis.
  - `Screen`, `Raster`, `Lens` and `UnitSquare` are the planes of the
    camera and its samples.
- `values.h`: `Point`, a position; `Vector`, a move; and `Normal`, which way
  a surface faces. Each has a space and a scalar, such as `Pointf<World>`
  and `Vectord<Object>`.
  - Their operations: what adds to what, dot and cross products, lengths,
    and the points between two points.
  - Each type is laid out as the Imath type it stands for. Only
    `umbra::base::math` converts it, through `imath_internal::Access`.
- `direction.h`: `Direction`, a vector of unit length, that is, of length 1.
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
- `transform.h`: `Transform<From, To>`, which carries values of one space
  into another. It scales, turns, shears and translates.
  - A transform is made from its numbers row by row, or as a translation, a
    scale or Euler angles.
  - It carries a point, a vector, a direction (into a vector), a normal or
    a box of one space into the other.
  - It composes left to right, inverts, interpolates, and has a
    determinant.
  - `AreaScale` and `SteradianScale` are the factors by which it grows an
    area and a solid angle, which is a cone of directions.
  - The file also holds the operations on Imath's own types that Imath has
    no function for. These are a point's affine image, a normal's image by
    the cofactor matrix, and a matrix's numbers row by row.
- `projection.h`: `Projection<From>`, which carries a point onto the image,
  in `Ndc`. It divides by the depth, so that far things come out smaller. A
  transform composed with a projection is a projection.
- `plane.h`: `Point2` and `Vector2`, the two-dimensional values of a plane
  space, such as `Point2f<Screen>` and `Vector2f<Raster>`, and their
  algebra. In integers, `Point2i<Raster>` is a pixel's column and row, and
  `Vector2i<Raster>` a size in pixels. `UniformX` and `UniformY` give each
  uniform number of a point of the unit square alone.
- `box.h`: `Box`, a box of a space with its sides along the axes. A box is
  empty by default, and grows to hold points. The file also gives the point
  of a box closest to a point.
- `rotation.h`: `Rotation<From, To>`, a turn about an axis, held as the four
  numbers of a unit quaternion. It is made from its numbers, or from an axis
  and an angle. It gives its transform. The file also gives slerp, which
  blends two rotations at an even speed, the shorter way round.
- `decomposition.h`: the polar decomposition of a transform into a
  stretch, a rotation and a translation. It also gives the inverse, and the
  interpolation of stretches, for the motion blur of the delegate.
  `LargestScale` gives the most that a transform stretches a length. The
  file is host code.
- `scalar.h`: the scalar functions of Imath that umbra uses: `Lerp`,
  `Clamp` and `IsFinite`. `IsWithinUnit` says whether a number lies in
  [0, 1].
- `random.h`: `Random48`, a sequence of random-looking numbers that a seed
  repeats, by Imath's 48-bit generator, for the scenes of the benchmarks. It
  is host code.

No module other than `math` and the bridges of `bridge` names Imath.
`checks/imath.py` fails a file that does. `forge lint` and the pre-commit
hook run it. `docs/adr/0067-the-rest-of-imath-carries-its-space.md` gives
the reasons.
