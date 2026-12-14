# Points, vectors and transforms carry their space

Revised by docs/adr/0067-the-rest-of-imath-carries-its-space.md: the rest
of Imath carries its space too, NDC is a tagged space, the image of a
`Projection`, and the conversions to and from Imath are private to
`umbra::math`, which `checks/imath.py` enforces.

This decision revises docs/adr/0019-imath-is-the-math-framework.md. It
supersedes its rule that umbra's vectors, points and matrices *are* Imath's
types, and its section "How umbra calls it". ADR 0019's other rule stands:
umbra writes no math function Imath already has, so every operation of
umbra's math types forwards to Imath's.

A point, a vector and a normal are three triples of numbers that mean
different things: a position, a displacement, and the direction
perpendicular to a surface. A transform carries each differently: a point
takes the translation and a vector does not, and a normal goes by the
inverse transpose of the linear part. Each value is also in a coordinate
space: an object's, the world's, the camera's, a light's. With Imath's
types, all three are one `V3f` whatever space it is in, and a transform is
one `M44f` whatever spaces it joins. The space lives in names
(`camera_to_world`, `object_to_world`) and comments ("in world space"),
which the compiler does not read. A vector used in the wrong space, or a
normal transformed as a vector, compiles and renders a plausible wrong
image, which no test of the image's shape catches. ADR 0019 refused a
layer over Imath because it would only pass calls through. With the kind
and the space in the type, it no longer does: the layer is what makes
those mistakes fail to compile.

## The rule

1. **umbra's code names umbra's math types.** Imath stays the framework
   underneath, and is named only in the module `umbra::math` and in the
   bridges of `ext`. This holds for all of Imath, reached in two stages:
   the points, vectors, normals and transforms first, the rest (2D vectors,
   3×3 matrices, boxes, quaternions, scalar helpers) last, with the check
   that keeps it so.
2. **What it revises.** See the opening: ADR 0019's rule that umbra's types
   are Imath's, and its section on how umbra calls Imath, go; its rule that
   umbra writes no function Imath has stays. Imath is a declared exception,
   for Imath alone, to docs/adr/0032-a-bridge-is-not-a-gateway.md and to
   `.out-of-scope/ext-as-a-strict-layer.md`: a module may call any other
   dependency directly, but names Imath only through `umbra::math`.
3. **`umbra::math` is a module of its own, not a bridge.** It is
   header-only and single-source: every function compiles for the CPU and
   for CUDA, by clang and by nvcc. It depends on Imath and `core` only, and
   every module may depend on it. It is not `ext/imath`, because `device`
   depends on no bridge, and a bridge holds nothing of how umbra renders.
4. **Six coordinate spaces: world, object, camera, light, dome and
   shading.** The five that have values in the code are tags today:
   `World`, `Object`, `Camera`, `Light` and `Dome`. The dome's space is
   the frame of a dome light's texture, its top pole along +Y: a texture
   maps in a frame of its own, which the stage's alignment of the pole
   with its up axis joins to the light's space, and so the dome's
   orientation is a `Transform<Dome, Light>`. Folding it into the light's
   space would make that space mean something else for a dome than for
   every other light. The shading space's tag, and the frame that
   carries a direction into it and back, arrive with the path tracer. NDC
   is not a tagged space: world-to-NDC is a projection, not an affine
   transform. The instancer's prim-to-instance intermediate is not a space
   either.
5. **Four kinds of value, by how each transforms** under M = (A, t): a
   `Point` (p·A + t), a `Vector` (v·A, of any length), a `Direction` (a
   vector of unit length) and a `Normal` (by the inverse transpose). A
   `Transform<From, To>` applied to a value of space `From` gives one of
   space `To`; applied to anything else it does not compile. `Direction`
   arrives with the functions that take a cosine. It is made only by
   normalizing a `Vector`, which gives the length it had as well, since
   callers need it, or by a construction checked by `UMBRA_DEBUG_ASSERT`.
   The cosine is a function of its own, which takes `Direction`s and
   `Normal`s only. A transformed `Direction` is a `Vector`, since a scale
   changes its length; a ray a device traces, whose distances are in units
   of its direction, keeps a `Vector`.
6. **A normal crosses a transform by the cofactor matrix** of its linear
   part, which is the inverse transpose times the determinant, and is
   renormalized: it divides by nothing and stays defined where the
   transform has no inverse. That is the only function that takes a normal
   to another space. A `Normal` is of unit length by invariant; a sum of
   normals not yet normalized is a `Vector`. The rule for both unit types,
   `Normal` and `Direction`: **a unit type is of unit length, always;
   where a zero can occur, the result carries the evidence beside it.** A
   `Normal` made from the zero vector, which has no direction, is asserted
   by `UMBRA_DEBUG_ASSERT`, as `Direction`'s checked construction is. A
   miss has no normal and is told by its distance, so the normal of a miss
   is a fixed unit placeholder that nothing reads. A `Normalization` of
   the zero vector keeps a zero direction, the one exception, since the
   length of 0 beside it tells it.
7. **Templates over the scalar, as Imath's are**, with Imath's suffixes:
   `Pointf<World>`, `Vectorf<Object>`, `Normalf<World>`,
   `Transformd<Object, World>`. The host computes in `double`, the kernels
   in `float`, and a device narrows when it builds its own structures.
   Changing precision is an explicit conversion that keeps the tags;
   applying a transform needs the same scalar on both sides.
8. **The algebra.** These compile: point − point = vector; point ± vector
   = point; vector ± vector = vector; scalar × vector = vector; the dot
   product of two vectors, or of a normal and a vector, of the same space.
   These do not: point + point; any operation across two spaces; a normal
   added to anything, or used as a vector without an explicit conversion.
   `Transform<A, B>` composed with `Transform<B, C>` is `Transform<A, C>`,
   left to right as row vectors compose; the inverse of `Transform<A, B>`
   is `Transform<B, A>`.
9. **A `Transform` is exactly the matrix it holds**: no inverse is stored
   beside it. Every type is trivially copyable, of standard layout, and of
   the size and alignment of the Imath type it stands for, each
   `static_assert`ed, so that an array of them is an array of Imath's type
   to a device. Imath's own `Vec3` and `Matrix44` are not trivially
   copyable, since their copy constructors are their own, so the types keep
   Imath's numbers as plain scalars, laid out as Imath lays them, and build
   Imath's type to compute.
10. **Converting to and from Imath is explicit and named**: `FromImath` and
    `ToImath`. While the migration lasts it is public, since migrated code
    meets code that is not yet, and the named conversion marks each
    crossing. The last issue of the migration closes it to everything but
    `umbra::math` and the bridges.

## Considered options

- **Names and review, as under ADR 0019.** Nothing to build, but the
  compiler checks nothing: every mix-up of spaces is found, if at all, by a
  reviewer reading names, or by a wrong image.
- **Types without a space tag.** `Point`, `Vector` and `Normal` alone catch
  a normal transformed as a vector, but not a world vector used in an
  object's space, the more common mistake.
- **Runtime tags in debug builds.** A space stored in each value and
  checked by assertions finds a mistake only on the paths a test runs, and
  makes a value larger in debug builds than in release, which the devices'
  fixed layouts cannot take.
- **A bridge `ext/imath`.** `device` depends on no bridge, and a bridge
  holds what makes a dependency ergonomic, not how umbra renders; spaces
  are the latter.
- **The types inside `core`.** `core` is the foundation of what umbra is
  and how it was built, and does not depend on Imath; putting the math
  there would make every module link Imath through it.
- **A transform that stores its inverse.** It would answer a normal's
  inverse transpose and an inverse transform without computing them, at
  twice the size, in arrays the devices copy, and with two matrices to
  keep in agreement. The cofactor matrix gives a normal's transform without
  an inverse.
- **An absent normal: an `std::optional`, or a hit-or-miss type.** A
  miss's normal would be no value instead of a placeholder, but the
  distance already tells a miss, and the only code that reads a normal
  reads a hit's; an optional costs space in the hits the hot path copies,
  and is not safe in the devices' kernels. Nor is the invariant relaxed to
  let a `Normal` be zero: then every reader would have to test it.
- **Everything in `float`.** The host's render data is in `double`, so that
  large worlds keep their precision until a device narrows them; one
  scalar would lose that or double the devices' memory.

## Consequences

- A value used in the wrong space, a normal transformed as a vector, or
  two points added fails to compile, with the space and the kind in the
  message.
- Reading a signature says which space a value is in; comments that only
  said that go, and comments that teach stay.
- The theory of coordinate spaces, of affine transforms and of normals has
  one owner, `umbra::math`'s headers, which the rest point at.
- Code is migrated in stages: the camera rays first, as the proof, then
  the rest once `Direction` exists. Until the last stage, migrated code
  meets code that is not, through `FromImath` and `ToImath`.
- `UMBRA_HOST_DEVICE` and `UMBRA_NONBLOCKING` move to `core`, so that
  `umbra::math` marks its functions without depending on `device`.
