# quantity

The `quantity` module holds umbra's typed numbers: a quantity with its
unit, an index, a count, a fraction and an identity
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
  - `numbered.h`: the tags of what a run numbers, and so the width of
    each. They are a frame, a render product, a sample pass, a sample, and
    a device of a render node. A total of passes over several products or
    frames has a wider tag of its own. The file names each index and count:
    `FrameIndex`, `FrameCount`, `ProductIndex`, `ProductCount`, `PassIndex`,
    `PassCount`, `SampleCount`, `DeviceIndex`, `PassTotal`.
  - `fraction.h`: `Fraction`, a share of a whole. An assertion keeps it
    within [0, 1].
- Identities, host-only:
  - `identity.h`: `RenderNodeId`, `NumaNode` and `CudaOrdinal`. Each is an
    `enum class` that only compares, and is written as its number.
- Formatting, host-only:
  - `quantity_format.h`: the `std::formatter` of each typed number. A
    quantity shows its unit. It is scaled by SI or binary prefixes, by the
    divisions of time, or to the unit its format names. A fraction shows
    as a percentage. An index and a count show as numbers.
- Arithmetic:
  - `apportion.h`: shares of a whole, rounded to whole numbers that add up
    to the whole. It uses Hamilton's method. The devices' percentages of a
    product's passes use it, and so do the cluster map's percentages.
  - `wrapping.h`: the wrapping multiply. It is the only overflow umbra
    means to happen.

The tests are in `tests/base/quantity/`.
