# The rest of Imath carries its space

This decision revises
docs/adr/0063-points-vectors-and-transforms-carry-their-space.md. It
completes the migration that ADR 0063's first rule announced in two stages.
The points, vectors, normals and transforms came first, and the rest of Imath
comes last. This decision replaces two of ADR 0063's rules:

- rule 4, where it says NDC is not a tagged space;
- rule 10, which kept the conversion to Imath public while the migration
  lasted.

After ADR 0063's first stage, umbra's code still named Imath for these:

- 2D values: the camera's screen window, the raster, the lens and
  pixel-filter samples, and chromaticities;
- the projection to NDC;
- boxes: a light's bounds, and the dicing of a subdivision surface;
- quaternions: the instancer's orientations, and the slerp of motion blur;
- the polar decomposition of a moving transform;
- the colors of materials and lights;
- scalar helpers (`lerp`, `clamp`, `finitef`).

Each of those values is in a space, or has a meaning of its own. A `V2f` or a
`Box3f` does not say which. And with `FromImath` and `ToImath` public, any
module could cross back into Imath. So nothing held ADR 0063's first rule.

## The decision

1. **2D values carry their space.** `Point2` and `Vector2` are typed by a
   plane space, as `Point` and `Vector` are by a 3D one. Four new tags name
   the planes the code has values in:
   - `Screen`, the camera's image plane, where the screen window is;
   - `Raster`, the image's pixels, where the resolution and the pixel
     filter's offsets are;
   - `Lens`, the thin lens's disk;
   - `UnitSquare`, the square [0, 1)² that a sampler's pairs of numbers
     fill.

   A 2D value that is not geometry gets a small type in its own module. A
   chromaticity is `ext::ffmpeg::Chromaticity`. The color differences of
   HDR10 are `movie`'s `ColorDifferences`.
2. **A projection is a type of its own.** `Projection<From>` is a projective
   4×4 into `Ndc`, a new tag. It applies to points, with the homogeneous
   divide, and to nothing else, since a projection carries no vector or
   normal. A `Transform<A, B>` composed with a `Projection<B>` is a
   `Projection<A>`. The `world_to_ndc` of a render product and of the
   protocol is a `Projection<World>`. Its bytes on the wire and in the
   product file are the same 16 numbers, row by row.
3. **Boxes are `Box<Space>`.** A box is empty by default, and grows to hold
   points. A `Transform<From, To>` carries a `Box<From>` to the `Box<To>`
   that bounds its image, by Imath's `affineTransform`. The point of a box
   closest to a point is Imath's `closestPointInBox`.
4. **Rotations are `Rotation<From, To>`.** A rotation is held as a unit
   quaternion. It is made from its four numbers, or from an axis and an
   angle. It is applied as a transform. The slerp between two rotations goes
   along the shortest arc. The instancer's orientations are rotations. Two
   functions move from the delegate's motion blur into `umbra::math`.
   `Decompose` splits a transform into a stretch, a rotation and a
   translation, the polar decomposition. `Recompose` is its inverse. The
   delegate keeps the theory of why it interpolates so.
5. **Colors are not geometry.** A color has no space in the sense of the
   tags, and no algebra of points and vectors. It is three numbers of a
   color space. A material's base color and a light's color are
   `device::Color`, the render data's own type. The bridges of OCIO and
   FFmpeg, and `movie`, take `std::array<float, 3>`.
6. **Scalar helpers forward to Imath**: `math::Lerp`, `math::Clamp` and
   `math::IsFinite`. The benchmarks' scenes draw from Imath's 48-bit
   generator, which is `math::Random48`.
7. **The conversions are closed.** `FromImath` and `ToImath` are private to
   each type. `umbra::math` reaches them through one friend,
   `imath_internal::Access`. The bridges of `ext` take umbra's types and read
   their numbers by name.
8. **A check keeps it so.** `forge lint` and the pre-commit hook run
   `checks/imath.py`. It fails a C++ file outside `include/umbra/math/`,
   `src/math/`, `include/umbra/ext/` and `src/ext/` that does any of these:
   - writes `Imath::`;
   - includes an `Imath/` header;
   - writes `using namespace Imath`;
   - names `imath_internal`.

   A module other than `math` links Imath only where its GPU kernels compile
   `umbra::math` with nvcc.

Behavior, precision and layouts do not change. Every type is laid out as the
Imath type it stands for, and `static_assert`ed. Every operation is the Imath
operation the code called before.

## Considered options

- **Untagged 2D types.** A `Vec2` without a space would only rename Imath's.
  The screen window, the raster and the lens are the planes where the
  camera's mistakes are made. A raster offset added to a screen point is one
  of them.
- **The projection as a `Transform<World, Ndc>`.** A transform is affine. It
  carries vectors and normals, and composes and inverts as one. A projection
  does none of that. A type that did would compute wrong values for them.
- **Colors as `Vector<Rgb>`.** A color is no displacement. The dot and cross
  products, the lengths and the transforms would all compile and mean
  nothing.
- **Leaving the conversions public, with a review rule.** Only reviewers
  would read the rule. With a friend and a check, the compiler and the lint
  hold it.
- **A check by clang-query.** Imath's names reach umbra's code through macros
  and templates. A text check is simple and fast, and runs in the pre-commit
  hook without a build.

## Consequences

- No module outside `math` and the bridges names Imath. The check fails a
  file that does, with the rule in its message.
- The camera's planes, the projection to NDC, the bounds and the rotations
  are typed by their space. Mixing them fails to compile.
- The theory of quaternions and of the polar decomposition has its owner in
  `umbra::math`. The motion blur that uses them points at it.
- A new value of a plane, a box, a rotation or a projection gets a tag for
  its space. Where it is not geometry, it gets a type in its module instead.
