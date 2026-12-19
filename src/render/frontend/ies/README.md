# ies

The LM-63 format of IES profiles, parsed from a file's text. An IES profile
is the measured photometry of a real luminaire. The module parses a
profile's photometry and its TILT data, each into a type of its own. It also
computes the tilt factor that the TILT data gives an instance of a light.

The module opens no file, and names no host copy and no other module of the
render frontend. `delegate` reads a profile's file through OpenUSD. Then it
fills the light's host copy from what the two parsers give
(`src/render/frontend/delegate/ies_profile.h`). That file explains what a
profile is.

The photometry parser is OpenUSD's pxrIES, which OpenUSD does not install.
So the module compiles pxrIES's two sources into itself. It is built with
exceptions and RTTI, to catch what pxrIES throws
(`src/render/frontend/ies/CMakeLists.txt`). No exception leaves the module,
and its public headers name no OpenUSD type.

The module depends on `core`, `math` and `quantity` only. `scene`,
`delegate` and `session` include it.

Public headers (`include/umbra/render/frontend/ies/`):

- `ies_photometry.h`: `ParseIesPhotometry`, which parses a profile's
  photometry through pxrIES. It returns `IesPhotometry`: the candela table
  that the file gives, and its power.
- `ies_tilt.h`: the TILT data and the tilt factor, whose theory the file
  owns.
  - `ParseIesTiltLine` and `ParseIesTiltFile`: parse a profile's TILT line,
    and a file that holds TILT data alone. The data is an `IesTilt`.
  - `UpAxis`: the stage's up axis, opposite to the direction of gravity.
  - `IesInclination`: the angle between a placed light's nadir and the
    stage's down direction.
  - `IesTiltFactor`: the factor that the TILT data gives at an inclination.

The tests are in `tests/render/frontend/ies/`.
