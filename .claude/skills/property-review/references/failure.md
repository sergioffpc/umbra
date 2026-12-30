# Question 3: does it survive the real world?

The four properties of this question decide what happens when something goes
wrong: a bad file, a hostile peer, a full disk, a signal in the middle of a
frame. Code that works on the good path is the easy half.

- [Robustness](#robustness)
- [Security](#security)
- [Observability](#observability)
- [Recovery](#recovery)

## Robustness

**Question.** When an input or the machine fails, does the code return a
clear error, and leave nothing broken behind?

**Applies to.** Every module that reads or writes outside the process:
`network/*`, `coordinator/*`, `render/frontend/delegate`, `session` and
`ies`, `base/bridge`, `base/machine`, `movie`, `denoise`, `apps/umbra` and
`apps/penumbra`.

**umbra's standard.**

- **Errors and language features**, **Interrupted system calls**, **Silent
  mistakes** and **Invariants** in `CONTRIBUTING.md`.
- *Errors and diagnostics* and *Safety* in `docs/architecture.md`. Input from
  outside is checked, and never asserted.
- ADR 0059, and ADRs 0024, 0085 and 0093 for peers that come, go and hang.
- The first quality goal: umbra ignores what it does not build, with a
  warning.

**Tools already check.**

- Every `std::expected` result is used (`bugprone-unused-return-value`).
- The modules build with `-fno-exceptions` and `-fno-rtti`, but for the
  bridges and the modules that **Errors and language features** names.
- The fuzz targets of `fuzz/` give umbra's own parsers made-up bytes:
  **Fuzz targets** in `CONTRIBUTING.md` lists them.

**Take stock of.** Every call that can fail and every input that the target reads:
what can go wrong, and what the code does then.

**Look for.**

- An assertion on something that an input can break. An assertion ends the
  program, so it belongs to umbra's own mistakes, and an error to the
  input's.
- An error dropped, or turned into a default value that the caller cannot
  tell from a real one.
- An error that does not say what failed and on what: the file, the prim, the
  peer, the frame.
- A file left half-written that a later run reads as whole.
- A read or a write that returns fewer bytes than asked, or that a signal
  interrupts.
- A full disk, a missing directory, a missing permission.
- A peer that sends nothing, sends slowly, or leaves in the middle of a
  message: find the wait that never ends.
- A retry with no limit and no pause.
- A file, a thread or a device's memory not given back on an error path.
- A size or a count from an input that overflows the type it lands in.
- An exception of a third-party library that leaves its bridge.
- A feature of a stage that umbra does not build, ignored with no warning.

**Proof.**

- `python3 -m forge fuzz <target> --seconds <n>`, for a parser that has a
  target.
- The end-to-end tests of `tests/end_to_end/`, which run the built
  executable.
- The transport in memory (`tests/network/transport/in_memory_transport.h`),
  to cut a connection at a chosen byte.
- A property test of a decoder over its whole domain.
- No new fuzz target is proposed outside umbra's own parsers of bytes from
  outside: **Fuzz targets** decides that.

## Security

**Question.** Can someone who controls an input make umbra do what its user
does not want?

**Applies to.** `network/transport`, `protocol`, `discovery` and `service`;
`coordinator/checkpoint` and `coordinator/directory`;
`render/frontend/ies`; the bridges that read files; `apps/umbra`; and
`apps/penumbra`, with its agent, its engine and its hosts.

**umbra's standard.**

- `docs/security.md`: the security requirements, the threat model, the trust
  boundaries and the weaknesses countered. Read it whole before this pass.
- Its section *What umbra does not provide* is decided. A peer that has
  joined a cluster is trusted, so what such a peer can do is no finding.
- ADRs 0022, 0031, 0038 and 0057.
- **Memory and ownership** and **Integers, conversions and booleans** in
  `CONTRIBUTING.md`.

**Tools already check.**

- A buffer read without a check is an error, outside a `// SAFETY:` region.
- The `asan` preset, and ClusterFuzzLite on the fuzz targets every day.
- The dependencies are pinned, and CI checks the pins.

**Take stock of.** Every place where bytes from outside enter, and every field decoded
from them: where the field is checked, and where it is used.

**Look for.** Take each trust boundary of `docs/security.md` that the target
touches, and follow the bytes from where they enter to where they are used:

- a length, a count or an offset from the network or a file used before it is
  checked: as the size of an allocation, the bound of a loop or an index;
- arithmetic on such a number that overflows before the check;
- a `// SAFETY:` region whose argument holds for honest input and fails for
  hostile input;
- a message accepted before the peer has proven the cluster token;
- the token compared in a time that depends on how much of it matches;
- the token in a log, a command line, a crash report or a file that others
  read;
- a name from a stage, a checkpoint or a peer used to build a path, so that
  it reaches outside the run directory;
- a file checked and then opened, with a moment between the two for a swap;
- an image or a profile whose header claims a size that exhausts memory;
- what a host that answers mDNS falsely can make a render node do.

In `apps/penumbra`:

- a database query or a command line built from the fields of a job;
- how the agent's SSH trusts a host, and what a container may reach;
- a secret stored in the database or printed.

**Proof.**

- The path from the boundary to the use, cited line by line. That makes the
  finding *verified*.
- A fuzz target that reaches it, or a made-up input written as a test.
- `/security-review` covers the pending changes of a branch. This pass covers
  the module as it stands.

## Observability

**Question.** When a render is slow or fails, does umbra say where and why,
to the person who has to fix it?

**Applies to.** `base/diagnostic`, `base/machine`, `contract/metric`,
`device/pipeline`, `network/service`, `coordinator/run`, `movie`, `denoise`,
`apps/umbra` and `apps/penumbra`.

**umbra's standard.**

- ADRs 0002, 0023, 0025, 0061, 0073, 0074, 0076 and 0102.
- `apps/umbra/diagnostics.md`: the messages, the report's fields and the
  hints.
- *Errors and diagnostics* and *What a render reports* in
  `docs/architecture.md`.

**Tools already check.** Nothing judges whether a message helps.

**Take stock of.** Every failure path and every phase of the target: what it reports,
through what, and with which subject.

**Look for.**

- A failure path that reports nothing.
- A message without its subject: which file, prim, peer, frame or device.
- A message that says what failed and gives no hint of what to do.
- One failure reported by every layer it passes through.
- A phase that takes real time, and that nothing times or reports.
- A fallback taken, or a feature ignored, in silence.
- A count that the code keeps and no report shows, or a field of the report
  that nothing fills.
- A figure whose unit or meaning `apps/umbra/diagnostics.md` does not state.
- A library that writes to stderr itself. ADR 0061 decides that a library
  reports through `diagnostic`, and the app presents.
- Debug or trace output on the hot path, where it is a wait.

**Proof.**

- Cause the failure and read what umbra says. A library's test captures it
  with `tests/base/diagnostic/diagnostics_capture.h`.
- Compare the message and the field with what the manual says of them.

## Recovery

**Question.** After a stop, by a signal, a crash or a lost render node, does
the run go on with no work lost and none counted twice?

**Applies to.** `coordinator/run`, `checkpoint` and `directory`,
`network/service`, `device/pipeline`, `movie`, `denoise`, `apps/umbra` and
`apps/penumbra`.

**umbra's standard.**

- *Suspending, cancelling and checkpoints*, *Resuming a run* and *Formats
  that outlive a build* in `docs/architecture.md`.
- ADRs 0026, 0030, 0039, 0053, 0056, 0057, 0090, 0093, 0098 and 0099.
- *Determinism* in `docs/architecture.md`: a resumed run draws the same
  samples.

**Tools already check.** `UMBRA_ASSERT` checks the invariants between
structures as umbra runs, such as that a render node holds the passes that
the ledger says it holds. `checkpoint_fuzzer` gives the reader of a
checkpoint made-up parts.

**Take stock of.** Every piece of state that outlives a stop: each file of the run
directory and each part of the checkpoint, with who writes it, when, and who
reads it back.

**Look for.**

- A pass folded into the checkpoint and rendered again after the resume, or
  dropped from both.
- A checkpoint written in place, so that a crash in the middle leaves
  neither the old one nor the new one.
- Two files that must agree, with a moment between their writes.
- A state of the run directory that no rule covers: a frame half-written, a
  file of an earlier run.
- A resume after a change of the stage, the settings, the crop or the kind
  of device: refused, or mixed in silence.
- A signal during each phase: the sync, the commit, the render, the write,
  the encode. Find the bound on the time each takes to stop.
- A second signal while the first is handled.
- A render node that leaves or hangs in the middle of a frame: follow its
  zones back to the counter.
- A render node that joins in the middle of a run.

**Proof.**

- The end-to-end tests that suspend and resume a run (`tests/end_to_end/`).
- A run stopped at a named point and resumed, compared with the same run
  without a stop, within the tolerances of
  `tests/references/reference_image.h`.
- The steps of the failure, written against the ledger's state at each one.
