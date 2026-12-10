# `ext` as a strict layer under the modules

umbra does not treat `src/ext/` as a layer that every call to a dependency
must pass through, nor as one that may know nothing of umbra's own modules.
It keeps no list of the modules allowed to include a third-party library,
and does not check includes against one.

## Why this is out of scope

A bridge under `src/ext/` makes one dependency ergonomic for umbra: it owns
the dependency's handles, turns its exceptions, errors and callbacks into
`std::expected` and umbra's log, redeclares the functions the hot path calls
with their effects, and converts between its types and umbra's. It is not
the only way to the dependency. Any module may call a dependency's API
directly, and uses the bridge when the bridge offers what it needs. Imath
alone is the exception: a module names it only through `umbra::math`
(docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).

What umbra demands holds wherever the call is: no exception enters umbra's
code, errors are `std::expected`, diagnostics go to umbra's log, and nothing
allocates or locks on the hot path. Those are properties of the calling
code, which the compiler's effect analysis, the sanitizers and review check.
Which header a file includes says nothing about them: the render delegate
calls OpenSubdiv and reads the stage through OpenUSD, the devices call
oneTBB and OpenQMC, and each does so within the rules.

Two requests follow from reading `ext` as a strict layer, and both are
declined:

- **A check of each module's third-party includes against an allow-list.**
  It would enforce a boundary that umbra does not have, and turn every new
  direct call into an entry to maintain.
- **Moving conversions out of a bridge because they use a module's types.**
  A conversion between a dependency's types and umbra's has to know both.
  The Embree bridge converts matrices, bounds, rays and hits to and from the
  types of `device`, and computes nothing; that is what a bridge holds, so
  the bridge depends on `device`.

## Prior requests

- #439: "Check each module's third-party includes against an allow-list"
- #440: "Move the light-shape conversion out of the Embree bridge into the
  CPU device"
