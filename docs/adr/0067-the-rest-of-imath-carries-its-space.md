# The rest of Imath carries its space

This decision revises
docs/adr/0063-points-vectors-and-transforms-carry-their-space.md. It
completes the migration that ADR's first rule announced in two stages:
the points, vectors, normals and transforms first, the rest of Imath last.
It replaces ADR 0063's rule 4 where it says NDC is not a tagged space, and
its rule 10, which kept the conversion to Imath public while the migration
lasted.

After ADR 0063's first stage, umbra's code still named Imath for 2D
values (the camera's screen window, the raster, the lens and pixel-filter
samples, chromaticities), for the projection to NDC, for boxes (a light's
bounds, the dicing of a subdivision surface), for quaternions (the
instancer's orientations, the slerp of motion blur), for the polar
decomposition of a moving transform, for the colors of materials and
lights, and for scalar helpers (`lerp`, `clamp`, `finitef`). Each of those
values is in a space or has a meaning of its own, which a `V2f` or a
`Box3f` does not say. And with `FromImath` and `ToImath` public, any module
could cross back into Imath, so nothing held ADR 0063's first rule.

## The decision

1. **2D values carry their space.** `Point2` and `Vector2` are typed by a
   plane space, as `Point` and `Vector` by a 3D one. Four new tags name
   the planes the code has values in: `Screen`, the camera's image plane,
   where the screen window is; `Raster`, the image's pixels, where the
   resolution and the pixel filter's offsets are; `Lens`, the thin lens's
   disk; and `UnitSquare`, the square [0, 1)² that a sampler's pairs of
   numbers fill. A 2D value that is not geometry gets a small type in its
   own module: a chromaticity is `ext::ffmpeg::Chromaticity`, the color
   differences of HDR10 are `movie`'s `ColorDifferences`.
2. **A projection is a type of its own.** `Projection<From>` is a
   projective 4×4 into `Ndc`, a new tag: it applies to points, with the
   homogeneous divide, and to nothing else, since a projection carries no
   vector or normal. A `Transform<A, B>` composed with a `Projection<B>` is
   a `Projection<A>`. The `world_to_ndc` of a render product and of the
   protocol is a `Projection<World>`, and its bytes on the wire and in the
   product file are the same 16 numbers, row by row.
3. **Boxes are `Box<Space>`**, empty by default and grown to hold points; a
   `Transform<From, To>` carries a `Box<From>` to the `Box<To>` that bounds
   its image, by Imath's `affineTransform`; and the point of a box closest
   to a point is Imath's `closestPointInBox`.
4. **Rotations are `Rotation<From, To>`**, held as a unit quaternion, made
   from its four numbers or an axis and an angle, and applied as a
   transform; the slerp between two rotations goes along the shortest arc.
   The instancer's orientations are rotations. The polar decomposition of a
   transform into a stretch, a rotation and a translation, and its
   inverse, move from the delegate's motion blur into `umbra::math`, as
   `Decompose` and `Recompose`; the delegate keeps the theory of why it
   interpolates so.
5. **Colors are not geometry.** A color has no space in the sense of the
   tags, and no algebra of points and vectors; it is three numbers of a
   color space. A material's base color and a light's color are
   `device::Color`, the render data's own type; the bridges of OCIO and
   FFmpeg, and `movie`, take `std::array<float, 3>`.
6. **Scalar helpers forward to Imath**: `math::Lerp`, `math::Clamp` and
   `math::IsFinite`. Imath's 48-bit generator, which the benchmarks'
   scenes draw from, is `math::Random48`.
7. **The conversions are closed.** `FromImath` and `ToImath` are private to
   each type, and `umbra::math` reaches them through one friend,
   `imath_internal::Access`. The bridges of `ext` take umbra's types and
   read their numbers by name.
8. **A check keeps it so.** `checks/imath.py`, run by `forge lint` and the
   pre-commit hook, fails a C++ file outside `include/umbra/math/`,
   `src/math/`, `include/umbra/ext/` and `src/ext/` that writes `Imath::`,
   includes an `Imath/` header, writes `using namespace Imath`, or names
   `imath_internal`. A module other than `math` links Imath only where its
   GPU kernels compile `umbra::math` with nvcc.

Behavior, precision and layouts do not change: every type is laid out as
the Imath type it stands for, `static_assert`ed, and every operation is the
Imath operation the code called before.

## Considered options

- **Untagged 2D types.** A `Vec2` without a space would only rename
  Imath's; the screen window, the raster and the lens are the planes where
  the camera's mistakes are made, a raster offset added to a screen point
  among them.
- **The projection as a `Transform<World, Ndc>`.** A transform is affine:
  it carries vectors and normals, and composes and inverts as one. A
  projection does none of that, and a type that did would compute wrong
  values for them.
- **Colors as `Vector<Rgb>`.** A color is no displacement: the dot and
  cross products, the lengths and the transforms would all compile and
  mean nothing.
- **Leaving the conversions public, with a review rule.** The rule would be
  read by reviewers only; with a friend and a check, the compiler and the
  lint hold it.
- **A check by clang-query.** Imath's names reach umbra's code through
  macros and templates; a text check is simple, fast, and runs in the
  pre-commit hook without a build.

## Consequences

- No module outside `math` and the bridges names Imath; the check fails a
  file that does, with the rule in its message.
- The camera's planes, the projection to NDC, the bounds and the
  rotations are typed by their space, and mixing them fails to compile.
- The theory of quaternions and of the polar decomposition has its owner
  in `umbra::math`; the motion blur that uses them points at it.
- A new value of a plane, a box, a rotation or a projection gets a tag for
  its space, or a type in its module where it is not geometry.
