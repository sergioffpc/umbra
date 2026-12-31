# Quantities carry their unit

This decision extends a rule to every quantity: a value is typed by what it
means, and two values of different meanings mix only through a named
conversion. Three records decide that rule for narrower cases:

- docs/adr/0063-points-vectors-and-transforms-carry-their-space.md and
  docs/adr/0067-the-rest-of-imath-carries-its-space.md, for geometry;
- docs/adr/0068-densities-are-typed-by-their-measure.md, for densities.

This decision revises docs/adr/0057-the-protocol-has-no-version-of-its-own.md
on one point: the protocol carries every duration as nanoseconds.

It revises docs/adr/0002-cli-diagnostics-on-stderr.md and
docs/adr/0023-phases-are-timed-and-reported.md on one point too: a size in
bytes is written with three significant digits, not with one decimal (rule
11).

It is built module by module. At the decision, umbra's code held about 500
declarations of a raw `float`, `double`, integer or `std::string` that carry
a unit or an identity. The angles and the lengths are the first to be typed
(#851). That work revised rule 2 on the calls into a dependency. The last
step of rule 10 (#857) revised rules 2 and 10 on the exceptions: those of
`umbra-raw-arithmetic` are a list beside its matcher, not `NOLINT`s.

A raw number says nothing of what it is. umbra's code shows it:

- umbra's light holds the diameter of a distant light and the half-angle of
  a spot's cone, both in degrees, beside IES angles in radians.
- The record a GPU reads holds a light's size in meters for every shape but
  the distant light, where it holds degrees.
- A shutter is in frames and a ray's time in fractions of the shutter, both
  `float` or `double`.
- A render node's number, a frame and a pass are all `std::uint32_t`. One
  function takes a frame and a render node in one order, and its neighbor
  takes them in the other.
- A USD time code travels under the name `frame`.
- A buffer's size divides by a hand-written 10⁶. That is right only while a
  constant stays in microseconds.

None of this is a bug today. Every one of them compiles when it becomes one.

## The decision

1. **One small type of quantities, umbra's own.** `core::Quantity<Unit,
   Rep>` holds one `Rep` and its unit as a tag type, as `umbra::math`'s
   values hold their space. It is `UMBRA_HOST_DEVICE` and `constexpr`. It is
   laid out as its `Rep` (`static_assert`ed), and compiled by clang and
   nvcc. It allows these operations:
   - quantities of one unit add, subtract and compare;
   - a quantity scales by a number without unit;
   - dividing two quantities of one unit gives a number without unit.

   Nothing else is allowed. It does no dimensional analysis, so meters times
   meters is no area by itself. A product with a meaning is a named
   function, as `ToSolidAngle` is in ADR 0068. A change of unit is a named
   function too (`ToRadians`, `ToDegrees`).
2. **Where a raw number may stand.** A raw arithmetic type or string may be
   a member, a parameter or a return type. It may be so only where its value
   has neither a unit nor an identity. A raw number stands in three places:
   - as a local within a function;
   - at a boundary: a dependency, and the encoders of the wire and of the
     files. It is converted there, in one named place, and never held in a
     member of umbra's own types;
   - where the value has no dimension by nature: a coefficient, a uniform
     number before it is used, or a ratio of two quantities of one unit.

   This is the line CLAUDE.md draws for `bool`.

   Where the conversion is depends on the dependency:
   - A dependency that has a bridge in `ext/` is converted by the bridge.
     The bridge's functions take and return typed values and convert inside.
     They document the unit the dependency wants. No module outside `ext/`
     calls `.Value()` to feed the dependency. On the hot path, in Embree's
     callbacks and OptiX's programs, the bridge's functions are inline in its
     header, so that the type costs nothing.
   - A dependency without a bridge is converted at its call, in one named
     function. Such dependencies are POSIX, Imath under `umbra::math`, and
     Hydra's values. So is a call its bridge does not wrap, as some of the
     CUDA runtime's.

   Under the `umbra-unit-*` rules, an exception is listed by its `NOLINT`
   and its reason. Under `umbra-raw-arithmetic`, it is an entry of that
   rule's list (rule 10).
3. **Identities, indices and counts.**
   - An identity only compares: a render node, a CUDA ordinal, a NUMA node,
     a port, a prim. It is an `enum class` with an explicit underlying type,
     as `device`'s prim ids are. A render node's id, a NUMA node and a CUDA
     ordinal live in `identity`, apart from the numbers of `quantity`.
   - An index orders and steps: a frame, a pass, a render product. It is an
     `Index<Tag>`. The difference of two indices is a `Count<Tag>`. An index
     plus a count is an index. Two indices do not add. An index's position
     in an array is a named accessor, used at the subscript.
   - A count, such as samples per pixel or passes, is a `Count<Tag>`. Counts
     of different tags do not mix.

   Each tag has one width everywhere. The wire keeps its widths.
4. **Angles.** `Radians<T>` and `Degrees<T>` are two units. Render data holds
   radians. Degrees stand only at the boundary, where UsdLux, UsdGeom and IES
   files author them, and in text for people. The delegate converts once, in
   the sync. Trigonometric functions take radians only. What an angle is, a
   diameter or a half-angle, is in its name and its documentation, not in
   its type. A field holds one unit. The size of a light's shape is in
   meters. A distant light's angular diameter is a field of its own, in
   radians.
5. **Lengths.** Every physical length of render data is `Meters<T>`: focal
   length, focus distance, aperture, clipping range, the shapes of lights,
   and the depth var. Scene units stand only at the boundary. So do the
   tenths of a unit that USD authors a focal length in. One named function
   of the delegate converts them, from the stage's meters per unit. A ray's
   `t` is a `RayParameter<T>`, without unit. A ray whose direction is a
   `Direction` gives its distance in meters by a named function. A ray with
   any `Vector`, as in a light's own space, gives only its parameter. Lengths
   in pixels are vectors of the `Raster` plane (ADR 0067), not a unit.
6. **Time.** Every duration of the host is a `std::chrono` duration.
   `.count()` appears only at a boundary. The devices' code has two types:
   - a `ShutterFraction`, in [0, 1] and asserted;
   - a `FrameOffset`, in frames.

   The two convert only through the camera's frame time. Embree and OptiX
   take the fraction at the call. A USD time code is a `TimeCode`, which is
   not an `Index<Frame>`. A rate of time codes per second times a duration is
   an interval of time codes. The protocol carries every duration as an
   `int64` of nanoseconds. The fields of a checkpoint that outlive a build
   keep their format.
7. **Bytes and fractions.** `Bytes` is a unit over `std::uint64_t`. `KiB`,
   `MiB` and `GiB` are named once, in `core`. A count of elements becomes
   bytes by a named function of its element's size. A rate of bytes per
   second times a `std::chrono` duration is bytes. A share is a `Fraction`,
   in [0, 1] and asserted. A percentage is no type, only the way a fraction
   is written (rule 11).
8. **Physical quantities and colors.** `Nits` (candelas per square meter),
   `Candelas`, `Kelvin`, `Nanometers` and `Stops` are units. Stops become a
   linear scale, a number without unit, by a named function. No value is a
   sentinel. A quantity that may be absent is an `std::optional` on the
   host. In a record a GPU reads, it sits beside an `enum class` that says
   whether it is there. A color is a `device::Color`, whose three floats are
   the only raw ones. A normal is a `math::Normal<World>`. A pixel's value
   holds the mean of its samples' normals. That mean is shorter than 1, so
   it is a `math::Vector<World>`, as a sum of normals is. A parameter
   without unit and within [0, 1], such as a roughness, is a `Fraction`.
9. **The network, builds and rationals.**
   - There is one IPv4 address and one `cluster::Endpoint`. mDNS's own
     address stands at its bridge. A port is an identity.
   - A host's name is a `HostName` and a cluster's a `ClusterName`, neither
     a bare string.
   - The address, the port and the host's name live in the module
     `identity`, apart from the numbers of `quantity`.
   - A version and a commit travel together as `cluster::Build`, wherever
     they appear.
   - One `Rational`, with a signed numerator and denominator, is every exact
     ratio, a frame rate among them. The bridges of OpenEXR and FFmpeg
     convert to their own at their boundary.
   - The AV1 encoder's quality and speed are two types, each asserted within
     its range.
10. **The lint keeps it so, in two steps.**
    1. clang-query matchers warn of a raw member, parameter or return type
       whose name says a unit or a role:
       - `umbra-unit-geometry` for the angles and the lengths: an angle, a
         distance, a radius, a depth, an aperture...;
       - `umbra-unit-identity` for the identities, the indices and the
         counts of rule 3, where a module has migrated them: a raw integer
         named for a frame, a pass, a product, the samples per pixel, an
         index, an ordinal, a session, a render node or a NUMA node;
       - `umbra-unit-field`, `umbra-unit-parameter` and `umbra-unit-return`
         for the others. They are a duration, bytes, a percentage, a frame,
         a pass, an index, an ordinal, a session, a port, a host, a commit,
         a version, an intensity, an exposure...

       `ext/` and the encoders are exempt. An exception elsewhere is a
       `NOLINT` with its reason. Each module's warnings become errors once
       it is migrated. The angles and the lengths become errors apart from
       the rest. So do the identities, the indices and the counts.
    2. Last, once every module is migrated, no public header of
       `include/umbra/` holds a raw arithmetic member or parameter outside a
       listed set of exceptions. `umbra-raw-arithmetic` fails on any other.
       It exempts the bridges, `base/quantity`, which implements the typed
       numbers, and the encoders. Its other exceptions live only in the
       reviewed list of its query, the custom check
       `umbra-raw-arithmetic` of `.clang-tidy`. The list groups them by
       reason, one reason per group. A `NOLINT` does not suppress the rule,
       so a new exception is a new entry, reviewed with its pull request.
11. **A quantity writes itself with its unit.** Each unit has a
    `std::formatter`. It is host-only, since `std::format` is not on the
    device. So `std::format("{}", distance)` and every log line write a
    value with its unit, scaled for a person to read. Each unit declares how
    it scales:
    - by SI prefixes, a step of 1000: millimeters, meters, kilometers;
      candelas; nits;
    - by binary prefixes, a step of 1024, for bytes (KiB, MiB, GiB). This
      formatter is the one way a size is written. `core::FormatBytes` is
      gone;
    - by the divisions of time, for durations: ns, µs, ms, s, then minutes
      and hours;
    - not at all, for kelvin, nanometers, stops and angles. Angles are
      written in degrees whatever they hold.

    A fraction is written as a percentage, with no space before its sign
    (`12.5%`). An option of its format fixes its decimals and its width:
    none (`15%`), one (`1.8%`), and a column of three digits (`  5%`). A
    percentage that is not rounded to the nearest is rounded before it is
    written. A progress line's is rounded down. Those that add up to 100
    are shared out by Hamilton's method. Identities, indices and counts are
    written as numbers. By default a value has three significant digits, and
    no trailing zeros. An option of the format fixes its unit, for columns
    that align. What programs read keeps raw numbers, with the unit in the
    key's name: JSON, reports for machines, the wire and the files.

    The text the diagnostics write does not change where it already shows a
    unit, with one exception. A size had one decimal (`512.0 MiB`, `9.8
    GiB`). It has the three significant digits of every quantity (`512 MiB`,
    `9.77 GiB`).

## Considered options

- **mp-units.** It analyses dimensions fully. But it supports neither nvcc
  nor clang 19, and the standard library it relies on is not on the device.
  The single-source modules, where the angles and the lengths are, would
  need a type of umbra's own anyway. Two systems of units would then need
  conversions between them and a bridge in `ext/`.
- **Dimensional analysis in umbra's own type.** Deriving a unit for every
  product and quotient would let meters times meters be square meters. It
  would cost a type system few readers follow. The products that mean
  something in a renderer are few. Each is better named and explained where
  it is written.
- **Names alone, `angle_degrees`, `size_bytes`.** They document the unit but
  stop no mistake, since the compiler reads no name.
- **A type per role, a diameter apart from a half-angle.** Roles multiply
  without end. The unit is where values are mixed by mistake.
- **A `ToString` per type.** It would be a second way to format beside
  `std::format`, which the logs and every message already use.
- **A rule for reviewers, with no lint.** It would hold only while the
  reviewers remember it.

## Consequences

- These mistakes fail to compile:
  - swapping two arguments of different meanings;
  - mixing degrees and radians, meters and scene units, or frames and
    fractions of a shutter;
  - mixing bytes and elements, or a fraction and a percentage.
- The path tracer (#102) is written with angles, lengths and wavelengths
  typed from its first line, with ADR 0068's densities.
- Every boundary with a dependency, the wire and the files converts in one
  named place. That place is where a reader looks for a unit.
- The migration is long. Until a module is migrated, the lint warns of its
  raw quantities instead of failing them.
