# Quantities carry their unit

This decision extends to every quantity what
docs/adr/0063-points-vectors-and-transforms-carry-their-space.md and
docs/adr/0067-the-rest-of-imath-carries-its-space.md decide for
geometry, and docs/adr/0068-densities-are-typed-by-their-measure.md for
densities: a value is typed by what it means, and two values of different
meanings mix only through a named conversion. It revises
docs/adr/0057-the-protocol-has-no-version-of-its-own.md on one point: the
protocol carries every duration as nanoseconds.

It is built module by module: at the decision, umbra's code held about 500
declarations of a raw `float`, `double`, integer or `std::string` that
carry a unit or an identity. The angles and the lengths are the first to be
typed (#851), which revised rule 2 on the calls into a dependency.

A raw number says nothing of what it is. umbra's light holds the diameter
of a distant light and the half-angle of a spot's cone, both in degrees,
beside IES angles in radians; the record a GPU reads holds a light's size
in meters for every shape but the distant light, where it holds degrees;
a shutter is in frames and a ray's time in fractions of the shutter, both
`float` or `double`; a render node's number, a frame and a pass are all
`std::uint32_t`, and a function takes a frame and a render node in one
order where its neighbor takes them in the other; a USD time code travels
under the name `frame`; a buffer's size divides by a hand-written 10⁶ that
is right only while a constant stays in microseconds. None of this is a
bug today, and every one of them compiles when it becomes one.

## The decision

1. **One small type of quantities, umbra's own.** `core::Quantity<Unit,
   Rep>` holds one `Rep` and its unit as a tag type, as `umbra::math`'s
   values hold their space. It is `UMBRA_HOST_DEVICE` and `constexpr`,
   laid out as its `Rep` (`static_assert`ed), and compiled by clang and
   nvcc. Quantities of one unit add, subtract and compare; a quantity
   scales by a number without unit; dividing two of one unit gives a number
   without unit. Nothing else: no dimensional analysis, so meters times
   meters is no area by itself, and a product with a meaning is a named
   function, as `ToSolidAngle` is in ADR 0068. A change of unit is a named
   function too (`ToRadians`, `ToDegrees`).
2. **Where a raw number may stand.** A raw arithmetic type or string is a
   member, a parameter or a return type only where its value has neither a
   unit nor an identity. It stands as a local within a function, at a
   boundary (a dependency, and the encoders of the wire and of the files),
   converted there in one named place, never in a member of umbra's own
   types, and where the value has no dimension by nature (a coefficient, a
   uniform number before it is used, a ratio of two quantities of one
   unit). This is the line CLAUDE.md draws for `bool`.

   Where the conversion is depends on the dependency. One that has a bridge
   in `ext/` is converted by the bridge: its functions take and return
   typed values, convert inside, and document the unit the dependency
   wants, and no module outside `ext/` calls `.Value()` to feed it. On the
   hot path, in Embree's callbacks and OptiX's programs, the bridge's
   functions are inline in its header, so that the type costs nothing. A
   dependency without a bridge (POSIX, Imath under `umbra::math`, Hydra's
   values), or a call its bridge does not wrap, as some of the CUDA
   runtime's, is converted at its call, in one named function. An exception is listed by its `NOLINT` and its reason.
3. **Identities, indices and counts.** An identity, which only compares (a
   render node, a CUDA ordinal, a NUMA node, a port, a prim), is an `enum
   class` with an explicit underlying type, as `device`'s prim ids are. An
   index, which orders and steps (a frame, a pass, a render product), is an
   `Index<Tag>`: the difference of two is a `Count<Tag>`, an index plus a
   count is an index, two indices do not add, and its position in an
   array is a named accessor used at the subscript. A count (samples per
   pixel, passes) is a `Count<Tag>`, and counts of different tags do not
   mix. Each tag has one width everywhere; the wire keeps its widths.
4. **Angles.** `Radians<T>` and `Degrees<T>` are two units. Render data
   holds radians; degrees stand only at the boundary, where UsdLux, UsdGeom
   and IES files author them, and in text for people. The delegate converts
   once, in the sync. Trigonometric functions take radians only. What an
   angle is, a diameter or a half-angle, is in its name and its
   documentation, not in its type. A field holds one unit: the size of a
   light's shape is in meters, and a distant light's angular diameter is a
   field of its own, in radians.
5. **Lengths.** Every physical length of render data is `Meters<T>`: focal
   length, focus distance, aperture, clipping range, the shapes of lights,
   the depth var. Scene units and the tenths of a unit USD authors a focal
   length in stand only at the boundary, converted by one named function
   of the delegate from the stage's meters per unit. A ray's `t` is a
   `RayParameter<T>`, without unit: a ray whose direction is a `Direction`
   gives its distance in meters by a named function, and a ray with any
   `Vector`, as a light's own space has, gives only its parameter. Lengths
   in pixels are vectors of the `Raster` plane (ADR 0067), not a unit.
6. **Time.** Every duration of the host is a `std::chrono` duration, and
   `.count()` appears only at a boundary. In the devices' code, a
   `ShutterFraction`, in [0, 1] and asserted, and a `FrameOffset`, in
   frames, are two types that convert only through the camera's frame
   time; Embree and OptiX take the fraction at the call. A USD time code
   is a `TimeCode`, which is not an `Index<Frame>`; a rate of time codes per
   second times a duration is an interval of time codes. The protocol
   carries every duration as an `int64` of nanoseconds; the fields of a
   checkpoint that outlive a build keep their format.
7. **Bytes and fractions.** `Bytes` is a unit over `std::uint64_t`, with
   `KiB`, `MiB` and `GiB` named once in `core`; a count of elements becomes
   bytes by a named function of its element's size; a rate of bytes per
   second times a `std::chrono` duration is bytes. A share is a
   `Fraction`, in [0, 1] and asserted; a percentage is no type, only the
   way a fraction is written (rule 11).
8. **Physical quantities and colors.** `Nits` (candelas per square meter),
   `Candelas`, `Kelvin`, `Nanometers` and `Stops` are units; stops become
   a linear scale, a number without unit, by a named function. No value is
   a sentinel: a quantity that may be absent is an `std::optional` on the
   host and, in a record a GPU reads, beside an `enum class` that says
   whether it is there. A color is a `device::Color`, whose three floats
   are the only raw ones; a normal is a `math::Normal<World>`, also in a
   pixel's value. A parameter without unit and within [0, 1], such as a
   roughness, is a `Fraction`.
9. **The network, builds and rationals.** One IPv4 address and one
   `cluster::Endpoint`; mDNS's own address stands at its bridge. A port is
   an identity. A host's name is a `HostName` and a cluster's a
   `ClusterName`, neither a bare string. A version and a commit travel
   together as `cluster::Build`, wherever they appear. One `Rational`, with
   a signed numerator and denominator, is every exact ratio, a frame rate
   among them; the bridges of OpenEXR and FFmpeg convert to their own at
   their boundary. The AV1 encoder's quality and speed are two types, each
   asserted within its range.
10. **The lint keeps it so, in two steps.** First, clang-query matchers
    warn of a raw member, parameter or return type whose name says a unit
    or a role: `umbra-unit-geometry` for the angles and the lengths (an
    angle, a distance, a radius, a depth, an aperture...), and
    `umbra-unit-field`, `umbra-unit-parameter` and `umbra-unit-return` for
    the others (a duration, bytes, a percentage, a frame, a pass, an index,
    an ordinal, a session, a port, a host, a commit, a version, an
    intensity, an exposure...); `ext/` and the encoders are exempt, and an
    exception elsewhere is a `NOLINT` with its reason. Each module's
    warnings become errors once it is migrated, the angles and the lengths
    apart from the rest.
    Last, once every module is, no public header of `include/umbra/` holds
    a raw arithmetic member or parameter outside a listed set of
    exceptions.
11. **A quantity writes itself with its unit.** Each unit has a
    `std::formatter`, host-only since `std::format` is not on the device,
    so that `std::format("{}", distance)` and every log line write a value
    with its unit, scaled for a person to read. Each unit declares how it
    scales: by SI prefixes, a step of 1000 (millimeters, meters,
    kilometers; candelas; nits); by binary prefixes, a step of 1024, for
    bytes (KiB, MiB, GiB), which `core::FormatBytes` becomes; by the
    divisions of time for durations (ns, µs, ms, s, then minutes and
    hours); or not at all, for kelvin, nanometers, stops and angles, which
    are written in degrees whatever they hold. A fraction is written as a
    percentage. Identities, indices and counts are written as numbers. By
    default a value has three significant digits; an option of the format
    fixes its unit, for columns that align. What programs read, JSON,
    reports for machines, the wire and the files, keeps raw numbers with
    the unit in the key's name, and the text the diagnostics write today
    does not change where it already shows a unit.

## Considered options

- **mp-units.** It analyses dimensions fully, but it supports neither nvcc
  nor clang 19, and the standard library it relies on is not on the
  device: the single-source modules, where the angles and the lengths are,
  would need a type of umbra's own anyway, and two systems of units would
  need conversions between them and a bridge in `ext/`.
- **Dimensional analysis in umbra's own type.** Deriving a unit for every
  product and quotient would let meters times meters be square meters, at
  the cost of a type system few readers follow; the products that mean
  something in a renderer are few, and each is better named and
  explained where it is written.
- **Names alone, `angle_degrees`, `size_bytes`.** They document the unit
  but stop no mistake: the compiler reads no name.
- **A type per role, a diameter apart from a half-angle.** Roles multiply
  without end; the unit is where values are mixed by mistake.
- **A `ToString` per type.** It would be a second way to format beside
  `std::format`, which the logs and every message already use.
- **A rule for reviewers, with no lint.** It would hold only while the
  reviewers remember it.

## Consequences

- Swapping two arguments of different meanings, mixing degrees and
  radians, meters and scene units, frames and fractions of a shutter,
  bytes and elements, or a fraction and a percentage fails to compile.
- The path tracer (#102) is written with angles, lengths and wavelengths
  typed from its first line, with ADR 0068's densities.
- Every boundary with a dependency, the wire and the files converts in one
  named place, which is where a reader looks for a unit.
- The migration is long; until a module is migrated, the lint warns of
  its raw quantities instead of failing them.
