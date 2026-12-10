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
  `Light` and `Dome`.
- `values.h`: `Point`, `Vector` and `Normal`, over a space and a scalar
  (`Pointf<World>`, `Vectord<Object>`), and their algebra: what adds to
  what, dot and cross products, lengths, and the points between two
  points. Each is laid out as the Imath type it stands for, and converts
  to and from it by name.
- `direction.h`: `Direction`, a vector of unit length, made by the
  normalization, which gives the length it divided by too, or by a
  construction checked in debug builds; and the cosine, between directions
  and normals only.
- `transform.h`: `Transform<From, To>`, an affine transform for row
  vectors, which carries a point, a vector, a direction (into a vector)
  or a normal of one space into the other, composes left to right,
  inverts and interpolates; and the operations on Imath's own types that
  Imath has no function for: a point's affine image, a normal's image by
  the cofactor matrix, and a transform's numbers row by row.
