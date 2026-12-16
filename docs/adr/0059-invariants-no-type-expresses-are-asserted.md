# Invariants no type expresses are asserted

umbra keeps what it can with its types and its analyzers: errors are
`std::expected`, choices are enums rather than `bool`, pointers carry
their nullability, Clang Thread Safety Analysis and the lifetime analysis
are errors, and libc++ checks its own preconditions in Debug builds
(`cmake/UmbraHardening.cmake`). None of them sees the invariants that hold
*between* structures, and those went unchecked: the three bugs of 0.2.1
each broke one silently. The films of a product were freed before it was
in its file (#648); a render node's films' thread read a `PartialFilms`
already freed, although a film sending (`kSending`) means it reads it
(#649); a run without a cluster waited forever for a render node that had
ended before it joined (#647). Each showed only as its consequences: a frame quietly
corrupted, or a run that hung.

## The decision

- **`UMBRA_ASSERT(condition, "why it always holds")`**, in
  `include/umbra/core/safety.h`, checks such an invariant. When it fails,
  it writes one line on stderr, the sentence, the condition, the file, line
  and function, then `abort()`s, so that the crash report
  (`apps/umbra/crash_report.h`) follows with the stack, and a test catches
  it as a death.
- **`UMBRA_DEBUG_ASSERT`**, the same, is compiled out of Release builds:
  its condition is type-checked but never evaluated. It is the one the hot
  path uses (`0003-no-allocations-on-the-hot-path.md`), and it may stand
  in a nonblocking function.
- **`UMBRA_EXPECTS` and `UMBRA_ENSURES`**, both `UMBRA_DEBUG_ASSERT`, state
  the contract of a public function of a rendering module: see "The
  rendering code states its contracts" below.
- **`UMBRA_UNREACHABLE("why")`** ends an exhaustive `switch`: a value no
  enumerator names ends the process as a broken assertion does.
- **The criterion.** An invariant that no type expresses, and whose
  violation would corrupt state silently, gets an `UMBRA_ASSERT`, with a
  sentence saying why it always holds. In practice: invariants between
  structures (the passes a ledger holds and the render nodes that hold
  them, a film and the write or send that reads it); the transitions of a
  state machine (`Member::State`, `FrameFeeds`' `Due`, `FilmRelease`); what
  a caller owes a module that the compiler cannot see (`Members::Begin`
  before the first `Next`); the arithmetic of passes and films (ranges
  sorted and disjoint, counts that add up). The rule is in
  `CONTRIBUTING.md`, "Invariants".
- **Not asserted:** input and failures of the system, bytes from the
  network, files, OpenUSD, which stay `std::expected`; nor every function,
  where an assertion would mostly restate the signature, as a comment that
  fails the deletion test does (`0020-code-teaches-rendering-theory.md`).

## UMBRA_ASSERT stays on in Release

A broken invariant in production ends umbra with a line that names it and
a crash report, rather than a frame quietly corrupted or a run that hangs.
The checks the criterion asks for run a few times per frame, per message
or per batch of passes, never per sample, so Release pays nothing it can
measure for them. The hot path, which runs per sample, uses
`UMBRA_DEBUG_ASSERT`, which costs a Release build nothing.

## The rendering code states its contracts

The criterion above is about state, and the rendering modules of
docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md
compute values. Their bugs are values too: a direction that is not of unit
length, a density of 0, a NaN born in one sample. The types catch some
(docs/adr/0063, 0067 and 0068), but a type says which space or measure a
number is in, not that it is finite. Nothing fails where such a value is
born; the image is a little wrong, or one pixel is lost, far from the
cause.

So a public function of these modules states its contract, for what no type
expresses: `UMBRA_EXPECTS(condition, "why it holds")`, on entry, a
precondition, what its caller owes it; `UMBRA_ENSURES(condition, "why it
holds")`, before it returns, a postcondition, what it owes its caller. The
names are those of the C++ Core Guidelines' support library. They are two so
that the line of a broken one says which side broke it, `precondition` or
`postcondition`.

- They are `UMBRA_DEBUG_ASSERT`, since these functions run per sample: the
  debug and sanitizer builds check them, and Release pays nothing. What
  Release must guard against, it checks apart, before the function that
  expects the result.
- The contracts stand at the boundary of a module. Inside it, the types and
  the tests keep the rest.
- What a type checks as it is made, its constructor states as its own
  contract, and no function checks it again.
- What a contract states, uniforms, indices, unit lengths, densities and
  weights, is in `CONTRIBUTING.md`, "Contracts".

## How it is written

The line goes straight to the C library's `stderr`, which is unbuffered,
not through the log (`include/umbra/core/log.h`): an invariant may break
while the log's own lock is held, or in a module that links no log, such
as the GPU module and the bridges. Nothing is formatted, so nothing is
allocated. The macros are header-only, so that every module, whatever it
links, may use them. In single-source code compiled for a GPU, a kernel
has neither stderr nor `abort()`: there a broken assertion traps, and the
kernel's launch fails on the host, without the line.

## Considered options

- **Off in Release, as libc++'s hardening is.** Release would pay nothing,
  but a broken invariant in production would show only as its
  consequences, which is how the bugs of 0.2.1 showed.
- **The C library's `assert`.** It is compiled out wherever `NDEBUG` is
  defined, which is every Release build, and it says only the condition,
  not why it should hold.
- **An assertion on every function's preconditions.** Most would restate
  what the types already say, and the few that matter would drown among
  them. The contracts of the rendering modules keep to what no type says,
  and to public functions.
- **One macro for both sides of a contract**, `UMBRA_DEBUG_ASSERT` itself.
  Its line would name the function but not whether to look for the bug in
  it or in its caller.
- **C++26's contracts**, `pre` and `post`. The language would state them on
  the declaration, but the clang and the nvcc umbra builds with do not compile
  them. The two macros map onto them one to one.

## What is not asserted yet

Two invariants of 0.2.1's bugs are kept otherwise, or not yet:

- A run without a cluster has a render node in it, joining it, or on its
  way (#647). Whether one is on its way depends on another process, so it
  stays a failure of the run, which the coordinator reports when the
  render node it started has ended without joining.
- `ProductPasses::Finished` once per `Rendering`. The render node names a
  product by its index alone, which the frame syncing ahead shares with
  the frame rendering, so a second `Finished` cannot be told from the
  first of another frame without naming the frame.

## Consequences

- A broken invariant ends a run, its render node or its coordinator,
  rather than going on; a cluster survives a render node lost, and a
  coordinator that aborts leaves the checkpoint it last wrote, from which
  the run resumes.
- Every assertion carries its sentence, which review checks as it checks a
  comment: it says why the condition holds, not what it is.
- An invariant a module keeps itself cannot be broken through its
  interface, so its assertion is tested by the tests that already drive
  the module, which must not trip it; the macros themselves have death
  tests (`tests/core/safety_test.cc`).
- `UMBRA_DEBUG_ASSERT` checks nothing in Release builds, so an invariant
  of the hot path, and a contract, is caught in Debug and under the
  sanitizers only.
- A contract is part of a function's interface: changing one means checking
  its callers, as changing a parameter does.
- A debug build aborts on a value that breaks a contract, so every test that
  renders checks the contracts on its way. An authored number that no
  boundary checks, such as an infinite color, aborts it too, where Release
  renders on.
