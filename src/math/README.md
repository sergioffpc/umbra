# math

umbra's own math types: points, vectors and normals typed by the coordinate
space they are in, and transforms typed by the spaces they join, so that a
value used in the wrong space, or a normal transformed as a vector, does
not compile (see
`docs/adr/0063-points-vectors-and-transforms-carry-their-space.md`).
Imath is the framework underneath: every operation forwards to Imath's.

Header-only and single-source: clang compiles it into the CPU devices and
nvcc into the GPU devices' kernels. It depends on Imath and `core` only, and
every module may depend on it.

Public headers (`include/umbra/math/`):

- `spaces.h`: the coordinate spaces, as tags: `World`, `Object`, `Camera`
  and `Light`.
- `values.h`: `Point`, `Vector` and `Normal`, over a space and a scalar
  (`Pointf<World>`, `Vectord<Object>`), and their algebra: what adds to
  what, dot and cross products, lengths and normalization. Each is laid out
  as the Imath type it stands for, and converts to and from it by name.
- `transform.h`: `Transform<From, To>`, an affine transform for row
  vectors, which carries a point, a vector or a normal of one space into
  the other, composes left to right, inverts and interpolates; and the
  operations on Imath's own types that Imath has no function for: a point's
  affine image, a normal's image by the cofactor matrix, and a transform's
  numbers row by row.
