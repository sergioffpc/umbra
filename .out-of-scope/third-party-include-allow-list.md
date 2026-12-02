# An allow-list of third-party includes per module

umbra does not check which modules include or call a third-party library,
and keeps no list of the modules allowed to.

## Why this is out of scope

A bridge under `src/ext/` makes one dependency ergonomic for umbra: it owns
the dependency's handles, turns its exceptions, errors and callbacks into
`std::expected` and umbra's log, redeclares the functions the hot path calls
with their effects, and converts between its types and umbra's. It is not
the only way to the dependency. Any module may call a dependency's API
directly, and uses the bridge when the bridge offers what it needs.

What umbra demands holds wherever the call is: no exception enters umbra's
code, errors are `std::expected`, diagnostics go to umbra's log, and nothing
allocates or locks on the hot path. Those are properties of the calling
code, which the compiler's effect analysis, the sanitizers and review check.
Which header a file includes says nothing about them: the render delegate
calls OpenSubdiv and reads the stage through OpenUSD, the devices call
oneTBB and OpenQMC, and each does so within the rules.

A check of includes against an allow-list would enforce a boundary that
umbra does not have, and would turn every new direct call into an entry to
maintain.

## Prior requests

- #439: "Check each module's third-party includes against an allow-list"
