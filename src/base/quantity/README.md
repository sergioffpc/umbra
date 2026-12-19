# quantity

The `quantity` module holds umbra's typed numbers: a quantity with its
unit, an index, a count, a fraction and the times of a render
(`docs/adr/0069-quantities-carry-their-unit.md`). It also holds how each is
written for a person. Two integer arithmetics go with them: the
apportionment of shares and the wrapping multiply.

The module depends on `core`. `math`, `prim`, `product` and the render
backend type their numbers with it, and so do most other modules.

Public headers (`include/umbra/base/quantity/`):

- Typed numbers. These headers are single-source: they compile for the CPU
  and the GPU.
  - `quantity.h`: `Quantity<Unit, Rep>`, a number typed by its unit, and
    what a unit is. It defines:
    - `Bytes`, with `kKiB`, `kMiB` and `kGiB`;
    - `Meters`;
    - `Radians` and `Degrees`, with `ToRadians` and `ToDegrees` between
      them.
  - `index.h`: `Index<Tag>`, a position in a sequence, and `Count<Tag>`,
    how many of a thing there are. The tag says what they number.
  - `fraction.h`: `Fraction`, a share of a whole. An assertion keeps it
    within [0, 1].
  - `shutter_time.h`: the two times of the devices' code. `FrameOffset` is
    a time relative to a frame, in frames. `ShutterFraction` is a time
    within the shutter, which an assertion keeps within [0, 1].
- Typed numbers of the host:
  - `time_code.h`: `TimeCode`, a position on a stage's timeline, and
    `TimeCodeInterval`, the time codes between two of them.
    `TimeCodesPerSecond` times a `std::chrono` duration is an interval. A
    time code writes itself as its number.
- Formatting, host-only:
  - `quantity_format.h`: the `std::formatter` of each typed number. A
    quantity shows its unit. It is scaled by SI or binary prefixes, by the
    divisions of time, or to the unit its format names. A fraction shows
    as a percentage. An index and a count show as numbers.
    `FormatMinutesAndHours` writes a duration from a minute on. The
    formatter and `diagnostic`'s `FormatDuration` both call it.
- Arithmetic:
  - `apportion.h`: shares of a whole, rounded to whole numbers that add up
    to the whole. It uses Hamilton's method. The devices' percentages of a
    product's passes use it, and so do the cluster map's percentages.
  - `wrapping.h`: the wrapping multiply. It is the only overflow umbra
    means to happen.

The tests are in `tests/base/quantity/`.
