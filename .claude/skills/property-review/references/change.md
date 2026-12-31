# Question 4: can it change?

The four properties of this question decide what the next change costs: how
long a newcomer takes to understand the code, how far a change spreads, how
soon a mistake shows, and whether it holds on every machine.

- [Legibility](#legibility)
- [Modularity](#modularity)
- [Testability](#testability)
- [Portability and parity](#portability-and-parity)

## Legibility

**Question.** Does a newcomer understand each function, and the theory behind
it, on the first read?

**Applies to.** Every module.

**umbra's standard.**

- The fifth quality goal of `docs/architecture.md`: the code teaches the
  rendering theory that it implements. Its reader knows C++ and school
  mathematics, and nothing of graphics.
- **Documentation**, **Writing**, **Style and lint** and **Shadowed names**
  in `CONTRIBUTING.md`.
- ADRs 0020 and 0072.
- `GLOSSARY.md`: each concept has one owner file, and the others point at it.

**Tools already check.**

- The size of a function, its branches, its nesting, its parameters and its
  cognitive complexity (clang-tidy).
- The description block of every file, the tense of the prose, and that no
  comment names an issue (`checks/`).
- The names of predicates, the flags that are `bool`, the values without a
  unit (clang-tidy's `custom-umbra-*` checks).
- The format of the code.

**Take stock of.** Every concept that the target introduces or relies on: the file
that explains it, and the places that use it.

**Look for.** What no tool can judge:

- a comment that says the name or the code again, and not the reason;
- a concept used before it is explained, or explained in two files in two
  ways;
- a formula with no words before it;
- a step that the reader has to work out alone;
- a name that says the type and not the role;
- two names for one thing, or one name for two, against `GLOSSARY.md`;
- a function within every limit that still does two things;
- a main path hidden among early returns and flags;
- a number in the code with no name and no source;
- code that departs from the method it cites, and does not say where;
- a concept with a shape, and no drawing.

**Proof.**

- A cold read. Give one function and its comments to a reader with no other
  context, such as a subagent that receives only that file. Ask what the
  function computes, and why each step is there. Where the account differs
  from what the code does, the finding is *verified*, and the report quotes
  the misreading.

## Modularity

**Question.** Does the module have one responsibility, behind an interface
simpler than what it hides?

This pass looks at the boundary of the target alone. `/architecture-review`
looks at umbra as a whole.

**Applies to.** Every module.

**umbra's standard.**

- The module's `README.md`, which states its single responsibility.
- **Modules** in `CONTRIBUTING.md`, and *Level 1* in `docs/architecture.md`.
- ADRs 0017, 0032, 0066 and 0075.

**Tools already check.** `python3 -m forge lint --only modules`: the module
graph has no cycle, a file includes only its module and the modules it
depends on directly, and the groups kept apart stay apart.

**Take stock of.** Every public header of the target: who includes it, and what each
of them uses.

**Look for.**

- Code that the README's one responsibility does not cover: a second reason
  for the module to change.
- An interface nearly as complex as what it hides.
- A public header that shows what the module holds: a type of a dependency,
  the layout of its state.
- Calls that must come in an order that no type enforces.
- One fact written on both sides of the boundary: a constant, a format, a
  layout.
- A parameter that passes through layers that never use it.
- An abstraction with one implementation and one caller.
- A bridge that holds umbra's own logic.

**Proof.**

- The pass's own table shows it: an interface whose callers all use the same
  small part, or all reach past it.
- Reading makes such a finding *verified*.

## Testability

**Question.** Does a mistake in this module make a test fail, soon and for a
clear reason?

**Applies to.** Every module with tests under `tests/<group>/<module>/`, and
the tests themselves.

**umbra's standard.** **Testing policy** in `CONTRIBUTING.md`. Read it whole
before this pass, since several of its rules run against habit:

- a test exercises the public interface of a module only;
- no code in `src/`, `include/` or `apps/` exists only to support the tests;
- no rule asks for a test of every source file, and coverage is no gate;
- a rendering algorithm is checked by the physical property that shows it
  right;
- a statistical test draws from a fixed seed, so that a failure is never a
  flake;
- tests run in parallel, each in a process of its own, with a time limit.

**Tools already check.** `python3 -m forge lint --only modules` fails when a
target other than a test or a benchmark reaches a test-support library.
`python3 -m forge coverage` reports the lines that no test reaches, for
information.

**Take stock of.** Every public function with rules of its own: the test that checks
it, or none.

**Look for.**

- A test that cannot fail: it checks what it has just set, its tolerance is
  wider than any mistake, or it checks no result.
- Behavior with rules of its own and no test of them.
- A test that reaches behind the public interface.
- A test that depends on the time, on a sleep, on the order of the tests, on
  a fixed port or on a shared file.
- A sampling routine or a material with no physical property test.
- Logic with rules of its own in the glue of `apps/umbra/`, where no unit
  test reaches it.
- A function that reads a clock, a file or a global itself, so that a test
  cannot give it one.

**Proof.**

- A mutation. Name one small change to the source that a test ought to
  catch, such as a sign, a bound or a swapped argument, and read the
  assertions for the one that sees it. When none does, the finding is
  *verified*.
- To measure it, apply the change in a git worktree of its own, run
  `python3 -m forge check --filter <regex>` there, and remove the worktree.
  Never apply it in the checkout under review.
- `python3 -m forge coverage`, for the lines that no test reaches.

## Portability and parity

**Question.** Does the same stage give the same image on x86-64 and arm64,
and on a CPU and a GPU?

**Applies to.** `device/cpu`, `device/gpu`, `render/backend/*`, `base/math`,
`base/machine`, `base/thread`, `base/bridge`, and every format that crosses
machines: `network/protocol` and `coordinator/checkpoint`.

**umbra's standard.**

- ADRs 0029, 0031, 0060, 0062, 0066, 0071 and 0091.
- *Single-source code* in `docs/architecture.md`: the CPU and the GPU share
  the math, and each runs its own strategy.
- **Testing policy**: one reference image serves amd64, arm64 and every
  preset, and the GPU is compared with the CPU.
- The images agree up to the rounding of floats. That is decided.

**Tools already check.**

- CI builds and tests both architectures.
- `python3 -m forge audit` checks what a build tree's files require of the
  machine.
- `tests/cpu_check/` checks umbra's CPU check on the features of other CPUs.

**Take stock of.** Every place where the machine shows: each condition on the
architecture, each intrinsic, each constant of a size or an alignment, each
atomic with a relaxed order, and each piece of code with a twin for the
other device.

**Look for.**

- Code under a condition on the architecture with one side missing, or with
  two sides that do different things.
- A stage of the renderer written twice, for the CPU and for the GPU, where
  one source serves both.
- A math function that is less precise on one device, by more than the
  tolerance.
- An assumption about the machine: the size of a page or of a cache line,
  the size or the sign of a type, the order of the bytes in a format that
  crosses machines.
- Undefined behavior that one architecture forgives: a shift too far, a load
  that is not aligned.
- An atomic read or written with a relaxed order that only x86-64 makes
  safe. arm64 reorders more.
- A feature assumed of a GPU or a driver that not every supported one has.

**Proof.**

- `tests/render/backend/integrator/device_agreement.h`, and the tests with
  the label `gpu`: `python3 -m forge check --label gpu`, on a GPU host.
- The reference image tests, which CI runs on both architectures.
- `python3 -m forge check --preset tsan --filter <regex>`, for an order of
  memory accesses.
- In a session with one architecture and no GPU, the finding is *suspected*,
  and the report gives the command for the other machine.
