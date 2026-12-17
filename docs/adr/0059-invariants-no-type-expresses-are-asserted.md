# Invariants no type expresses are asserted

umbra keeps what it can with its types and its analyzers:

- errors are `std::expected`;
- choices are enums rather than `bool`;
- pointers carry their nullability;
- Clang Thread Safety Analysis and the lifetime analysis are errors;
- libc++ checks its own preconditions in Debug builds
  (`cmake/UmbraHardening.cmake`).

None of them sees the invariants that hold *between* structures, and those
went unchecked. The three bugs of 0.2.1 each broke one silently:

- The films of a product were freed before the product was in its file
  (#648).
- A render node's films' thread read a `PartialFilms` already freed. Yet a
  film sending (`kSending`) means the thread reads it (#649).
- A run without a cluster waited forever for a render node that had ended
  before it joined (#647).

Each showed only as its consequences: a frame quietly corrupted, or a run
that hung.

## The decision

- **`UMBRA_ASSERT(condition, "why it always holds")`**, in
  `include/umbra/core/safety.h`, checks such an invariant. When it fails, it
  writes one line on stderr: the sentence, the condition, the file, line
  and function. Then it calls `abort()`. So the crash report
  (`apps/umbra/crash_report.h`) follows with the stack, and a test catches
  the failure as a death.
- **`UMBRA_DEBUG_ASSERT`** is the same, but compiled out of Release builds.
  Its condition is type-checked but never evaluated. The hot path uses it
  (`0003-no-allocations-on-the-hot-path.md`), and it may stand in a
  nonblocking function.
- **`UMBRA_EXPECTS` and `UMBRA_ENSURES`** are both `UMBRA_DEBUG_ASSERT`.
  They state the contract of a public function of a rendering module. See
  "The rendering code states its contracts" below.
- **`UMBRA_UNREACHABLE("why")`** ends an exhaustive `switch`. A value no
  enumerator names ends the process, as a broken assertion does.
- **The criterion.** An invariant gets an `UMBRA_ASSERT` when no type
  expresses it and its violation would corrupt state silently. The
  assertion carries a sentence saying why the invariant always holds. In
  practice, the criterion covers:
  - invariants between structures: the passes a ledger holds and the
    render nodes that hold them, a film and the write or send that reads
    it;
  - the transitions of a state machine: `Member::State`, `FrameFeeds`'
    `Due`, `FilmRelease`;
  - what a caller owes a module that the compiler cannot see:
    `Members::Begin` before the first `Next`;
  - the arithmetic of passes and films: ranges sorted and disjoint, counts
    that add up.

  The rule is in `CONTRIBUTING.md`, "Invariants".
- **Not asserted:**
  - input and failures of the system: bytes from the network, files,
    OpenUSD. These stay `std::expected`.
  - every function. There an assertion would mostly restate the signature,
    as a comment that fails the deletion test does
    (`0020-code-teaches-rendering-theory.md`).

## UMBRA_ASSERT stays on in Release

A broken invariant in production ends umbra with a line that names it and a
crash report. That beats a frame quietly corrupted or a run that hangs. The
checks the criterion asks for run a few times per frame, per message or per
batch of passes, never per sample. So Release pays nothing it can measure
for them. The hot path runs per sample, and uses `UMBRA_DEBUG_ASSERT`,
which costs a Release build nothing.

## The rendering code states its contracts

The criterion above is about state. The rendering modules of
docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md
compute values. Their bugs are values too: a direction that is not of unit
length, a density of 0, a NaN born in one sample. The types catch some
(docs/adr/0063, 0067 and 0068). But a type says which space or measure a
number is in, not that it is finite. Nothing fails where such a value is
born. The image is a little wrong, or one pixel is lost, far from the
cause.

So a public function of these modules states its contract, for what no
type expresses:

- `UMBRA_EXPECTS(condition, "why it holds")`, on entry, is a precondition:
  what its caller owes it.
- `UMBRA_ENSURES(condition, "why it holds")`, before it returns, is a
  postcondition: what it owes its caller.

The names are those of the C++ Core Guidelines' support library. There are
two, so that the line of a broken one says which side broke it,
`precondition` or `postcondition`.

- They are `UMBRA_DEBUG_ASSERT`, since these functions run per sample. The
  debug and sanitizer builds check them, and Release pays nothing. What
  Release must guard against, it checks apart, before the function that
  expects the result.
- The contracts stand at the boundary of a module. Inside it, the types and
  the tests keep the rest.
- A type's constructor states as its own contract what the type checks as
  it is made. No function checks that again.
- `CONTRIBUTING.md`, "Contracts", lists what a contract states: uniforms,
  indices, unit lengths, densities and weights.

## How it is written

The line goes straight to the C library's `stderr`, which is unbuffered. It
does not go through the log (`include/umbra/core/log.h`). An invariant may
break while the log's own lock is held. It may also break in a module that
links no log, such as the GPU module and the bridges. Nothing is formatted,
so nothing is allocated. The macros are header-only, so that every module,
whatever it links, may use them.

Single-source code compiled for a GPU is different. There a kernel has
neither stderr nor `abort()`. A broken assertion traps, and the kernel's
launch fails on the host, without the line.

## Considered options

- **Off in Release, as libc++'s hardening is.** Release would pay nothing.
  But a broken invariant in production would show only as its
  consequences, which is how the bugs of 0.2.1 showed.
- **The C library's `assert`.** It is compiled out wherever `NDEBUG` is
  defined, which is every Release build. It says only the condition, not
  why it should hold.
- **An assertion on every function's preconditions.** Most would restate
  what the types already say, and the few that matter would drown among
  them. The contracts of the rendering modules keep to what no type says,
  and to public functions.
- **One macro for both sides of a contract**, `UMBRA_DEBUG_ASSERT` itself.
  Its line would name the function. It would not say whether to look for
  the bug in the function or in its caller.
- **C++26's contracts**, `pre` and `post`. The language would state them on
  the declaration. But the clang and the nvcc umbra builds with do not
  compile them. The two macros map onto them one to one.

## What is not asserted yet

Two invariants of 0.2.1's bugs are kept otherwise, or not yet:

- A run without a cluster has a render node in it, joining it, or on its
  way (#647). Whether one is on its way depends on another process. So it
  stays a failure of the run. The coordinator reports it when the render
  node it started has ended without joining.
- `ProductPasses::Finished` once per `Rendering`. The render node names a
  product by its index alone. The frame syncing ahead shares that index
  with the frame rendering. So a second `Finished` cannot be told from the
  first of another frame without naming the frame.

## Consequences

- A broken invariant ends a run, its render node or its coordinator, rather
  than going on. A cluster survives a render node lost. A coordinator that
  aborts leaves the checkpoint it last wrote, and the run resumes from it.
- Every assertion carries its sentence. Review checks the sentence as it
  checks a comment: it says why the condition holds, not what it is.
- An invariant a module keeps itself cannot be broken through its
  interface. So the tests that already drive the module test its
  assertion, and must not trip it. The macros themselves have death tests
  (`tests/core/safety_test.cc`).
- `UMBRA_DEBUG_ASSERT` checks nothing in Release builds. So an invariant of
  the hot path, and a contract, is caught only in Debug and under the
  sanitizers.
- A contract is part of a function's interface. Changing one means
  checking its callers, as changing a parameter does.
- A debug build aborts on a value that breaks a contract. So every test
  that renders checks the contracts on its way. An authored number that no
  boundary checks, such as an infinite color, aborts a debug build too. A
  Release build renders on.
