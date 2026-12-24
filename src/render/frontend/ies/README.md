# ies

The `ies` module reads IES profiles. An IES profile is a text file in which a
maker of lamps publishes how bright a real lamp is in each direction, as
measured in a laboratory. A scene can name one for a light, so that the light
spreads as the real lamp does. The format of the file is LM-63.

The module takes the text of such a file, and gives numbers that are checked
and typed by their unit. It does three things:

- It parses the photometry: the table of brightness by direction.
- It parses the TILT data: a second, short table, which some profiles hold. It
  says how the lamp's light changes when the lamp is mounted at an angle.
- It computes the tilt factor: the number that the TILT data gives for one
  lamp of the scene, by the angle that the lamp is mounted at.

The module opens no file, and names no host copy and no other module of the
render frontend. `delegate` reads the file through OpenUSD, gives its text to
the two parsers, and fills the light's host copy from what they return.
`src/render/frontend/delegate/ies_profile.h` does so, and explains what a
profile is.

The photometry is parsed by OpenUSD's own parser, pxrIES. OpenUSD does not
install it, so the module compiles pxrIES's two sources into itself. pxrIES may
throw exceptions, which umbra's code does not use. So the module is built with
exceptions and RTTI, and catches them
(`src/render/frontend/ies/CMakeLists.txt`). No exception leaves the module, and
its public headers name no OpenUSD type.

The module depends on `core`, `math` and `quantity` only. `scene`,
`delegate` and `session` include it.

Public headers (`include/umbra/render/frontend/ies/`):

- `ies_photometry.h`: `ParseIesPhotometry`, which parses a profile's
  photometry through pxrIES. It returns an `IesPhotometry`: the angles, the
  brightness in candelas at each pair of them, and the power, which is the
  mean brightness.
- `ies_tilt.h`: the TILT data and the tilt factor, which the file explains.
  - `ParseIesTiltLine` and `ParseIesTiltFile`: parse a profile's TILT line,
    and a file that holds TILT data alone. The data is an `IesTilt`.
  - `UpAxis`: the stage's up axis, opposite to the direction of gravity.
  - `IesInclination`: the angle between where a placed light aims and
    straight down.
  - `IesTiltFactor`: the factor that the TILT data gives at an inclination.

The tests are in `tests/render/frontend/ies/`.
