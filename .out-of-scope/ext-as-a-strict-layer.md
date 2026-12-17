# `ext` as a strict layer under the modules

umbra does not treat `src/ext/` as a layer that every call to a dependency
must pass through. Nor is `src/ext/` a layer that may know nothing of
umbra's own modules. umbra keeps no list of the modules allowed to include
a third-party library, and checks includes against no such list.

## Why this is out of scope

A bridge under `src/ext/` makes one dependency ergonomic for umbra. The
bridge does four things:

- it owns the dependency's handles;
- it turns the dependency's exceptions, errors and callbacks into
  `std::expected` and umbra's log;
- it redeclares, with their effects, the functions that the hot path calls;
- it converts between the dependency's types and umbra's.

A bridge is not the only way to its dependency. Any module may call a
dependency's API directly. A module uses the bridge when the bridge offers
what the module needs. Imath alone is the exception: a module names Imath
only through `umbra::math`
(docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).

umbra's demands hold wherever the call is:

- no exception enters umbra's code;
- errors are `std::expected`;
- diagnostics go to umbra's log;
- nothing allocates or locks on the hot path.

These are properties of the calling code. The compiler's effect analysis,
the sanitizers and review check them. The headers a file includes say
nothing about them. The render delegate calls OpenSubdiv and reads the
stage through OpenUSD. The devices call oneTBB and OpenQMC. Each does so
within the rules.

Two requests follow from reading `ext` as a strict layer. umbra declines
both:

- **A check of each module's third-party includes against an allow-list.**
  The check would enforce a boundary that umbra does not have. Every new
  direct call would become an entry to maintain.
- **Moving conversions out of a bridge because they use a module's types.**
  A conversion between a dependency's types and umbra's has to know both.
  The Embree bridge converts matrices, bounds, rays and hits to and from
  the types of `device`, and computes nothing. That is what a bridge holds,
  so the bridge depends on `device`.

## Prior requests

- #439: "Check each module's third-party includes against an allow-list"
- #440: "Move the light-shape conversion out of the Embree bridge into the
  CPU device"
