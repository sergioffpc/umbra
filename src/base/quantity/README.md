# quantity

The `quantity` module holds umbra's typed numbers: a quantity with its
unit, an index, a count, a fraction and the times of a render
(`docs/adr/0069-quantities-carry-their-unit.md`). It also holds how each is
written for a person. Two integer arithmetics go with them: the
apportionment of shares and the wrapping multiply. It holds an exact ratio
too. What only identifies a thing is `identity`'s.

The module depends on `core`. `math`, `prim`, `product` and the render
backend type their numbers with it, and so do most other modules.

Public headers (`include/umbra/base/quantity/`):

- Typed numbers. These headers are single-source: they compile for the CPU
  and the GPU.
  - `quantity.h`: `Quantity<Unit, Rep>`, a number typed by its unit, and
    what a unit is. It defines:
    - `Bytes`, with `kKiB`, `kMiB` and `kGiB`, and `BytesOf`, the size of
      a count of elements;
    - `Meters`;
    - `Radians` and `Degrees`, with `ToRadians` and `ToDegrees` between
      them;
    - `Nanometers`, for a wavelength of light;
    - `Nits`, `Candelas` and `Kelvins`, for a luminance, a luminous
      intensity and a color temperature;
    - `Stops`, for an exposure. `ToLinearScale` gives the factor that an
      exposure scales light by.
  - `index.h`: `Index<Tag>`, a position in a sequence, and `Count<Tag>`,
    how many of a thing there are. The tag says what they number.
  - `numbered.h`: the tags of what a run numbers, and so the width of
    each. They are a frame, a render product, a sample pass, a sample, and
    a device of a render node. A total of passes over several products or
    frames has a wider tag of its own. It also holds the tags of what
    several components count: a product's pixels and channels, a device's
    batches and dropped samples, a run's render nodes, a connection's TCP
    segments, and the motion samples of a moving thing. The file names each
    index and count: `FrameIndex`, `FrameCount`, `ProductIndex`,
    `ProductCount`, `PassIndex`, `PassCount`, `SampleCount`, `DeviceIndex`,
    `DeviceCount`, `PassTotal`, `PixelCount`, `ChannelCount`, `BatchCount`,
    `SampleTotal`, `RenderNodeCount`, `SegmentCount`, `MotionSampleCount`. A
    module's own tags live beside the concept they count, as
    `contract::film::FilmFloatIndex` does.
  - `fraction.h`: `Fraction`, a share of a whole. An assertion keeps it
    within [0, 1]. `ShareOf` makes the share a part is of its whole.
    `FromHundredths` makes the share of a whole percentage, and
    `RoundToHundredths` rounds a share to one. `kHundredths` is the one
    conversion between a share and a percentage, and `HundredthsOf` the
    one place it turns a share into its percentage's number.
  - `rational.h`: `Rational`, an exact ratio of two signed integers, such
    as a frame rate of 24000/1001. An assertion keeps its denominator above
    0. The bridges of OpenEXR and FFmpeg convert it to their own.
  - `shutter_time.h`: the two times of the devices' code. `FrameOffset` is
    a time relative to a frame, in frames. `ShutterFraction` is a time
    within the shutter, which an assertion keeps within [0, 1].
- Typed numbers of the host:
  - `time_code.h`: `TimeCode`, a position on a stage's timeline, and
    `TimeCodeInterval`, the time codes between two of them.
    `TimeCodesPerSecond` times a `std::chrono` duration is an interval. A
    time code writes itself as its number.
- Rates, host-only:
  - `byte_rate.h`: `BytesPerSecond`, a rate of bytes, and `BytesIn`, the
    bytes a rate carries in a `std::chrono` duration.
- Formatting, host-only:
  - `quantity_format.h`: the `std::formatter` of each typed number. A
    quantity shows its unit. It is scaled by SI or binary prefixes, by the
    divisions of time, or to the unit its format names. It is the one way a
    size in bytes is written: "512 MiB". A fraction shows as a percentage,
    "12.5%", and its format fixes its decimals and its width. An index and
    a count show as numbers. `FormatMinutesAndHours` writes a duration from
    a minute on. The formatter and `diagnostic`'s `FormatDuration` both
    call it.
- Arithmetic:
  - `apportion.h`: shares of a whole, rounded to whole numbers that add up
    to the whole. It uses Hamilton's method. The devices' percentages of a
    product's passes use it, and so do the cluster map's percentages.
  - `wrapping.h`: the wrapping multiply. It is the only overflow umbra
    means to happen.

The tests are in `tests/base/quantity/`.
