# Core reports diagnostics; the app presents them

This decision revises docs/adr/0002-cli-diagnostics-on-stderr.md: its rules
for what the user sees on stderr stay as they are, and are now the rules of
`apps/umbra`, not of `core`. ADR 0023's single measurement of each phase's
time (docs/adr/0023-phases-are-timed-and-reported.md) stays in `core`. It
revises ADR 0023 on what writes each phase's line: the app's sink, not
`ProgressPhase`.

`core` is the bottom layer of umbra's libraries, yet it also owned how the
command line presents its diagnostics. `ProgressPhase` counted and timed
each phase, which the libraries need, and it also drew the progress line on
stderr: it detected the terminal, redrew the line in place every 100 ms or
wrote one every 10%, worded `done.` and `failed.`, the rate and the time
left, and kept the suffix a cancel's countdown ends the line with. The log
formatted each message, wrote it on stderr above the progress line, and
opened the files `UMBRA_LOG` names. Only `apps/umbra` configured either.
How a command-line program presents itself is the app's concern; the
libraries (`delegate`, `coordinator`, `device`, `render`, `movie`) only
need to report what happened.

## The decision

Each of the two is split the same way: what the libraries call and depend
on stays in `core`, and reports events through a sink installed at run
time, as `core::LogHook` already did for the GPU module; the sink, which is
everything about presentation, is the app's.

- **Stays in `core`.** `ProgressPhase` counts the work with an atomic
  counter, without allocating or locking
  (docs/adr/0003-no-allocations-on-the-hot-path.md), reads the clock at its
  start and end, and hands back the phase's time. It reports to a
  `ProgressSink` that it began, and that it finished, with its time and
  sizes, or failed; a phase that runs beside the one shown begins only once
  its line may show. A notice that must stay in view while it holds, the
  countdown of a cancel, is reported apart (`SetProgressNotice`). The log
  keeps the `UMBRA_LOG_*` macros, the levels, the components and the
  per-component filter, which formats a message only when its level is
  enabled, and hands each enabled message, unformatted, to a `LogSink`.
- **Moves to `apps/umbra`.** The sinks: writing on stderr and detecting the
  terminal (`stderr_output.h`); the progress line drawn in place or every
  10%, its wording of done, failed, rate and time left, and the notice as a
  suffix of the line drawn in place or as one line elsewhere
  (`progress_output.h`); the format of a log line, keeping log lines above
  the progress line, parsing `UMBRA_LOG` and opening its destinations
  (`log_output.h`). `ConfigureProgress` and `ConfigureLogging` are the
  app's.
- **Without a sink nothing is written.** A library used without the app,
  or in a test, draws and writes nothing, and every phase is still timed.
  No level is enabled without a log sink, so no message is formatted
  either.
- **A phase advances by being read.** The sink reads the phase's counters
  at its own pace, from a thread of its own, between the phase's begin and
  end. A report per `Add` would put a call through the sink on the hot
  path.

## Considered options

- **Keep it all in `core`.** The libraries would keep depending on the
  terminal and on a format written for people, and a test of a library
  would see its diagnostics only by capturing stderr.
- **Function pointers, as `LogHook`.** A sink of progress keeps state per
  phase (its timer thread, the tenths written), and an interface groups the
  events of one kind; `LogHook` stays as it is, for the GPU module, which
  links no umbra module: its messages reach the app's sink through
  `core::LogAt`.
- **A timer thread in `core` reporting each advance.** The 100 ms and the
  10% are presentation; a library without a sink would start threads for
  nothing.
- **Formatting the line in `core`, writing it in the app.** The prefixes,
  the column of a trace line and the wording of a phase are what the user
  sees, which ADR 0002 decides for the command line, not for the libraries.

## Consequences

- `umbra`'s output on stderr is unchanged, on a terminal and off it, with
  `-q` and with `UMBRA_LOG`.
- `src/core` writes nothing on stderr for the log or the progress; only
  `UMBRA_ASSERT`'s abort (`include/umbra/core/safety.h`) writes there
  itself, on purpose, since an invariant may break with the log's lock held.
- `apps/umbra` installs its log sink first thing in `main`, at the default
  settings, so that a usage error of the command line is shown, and again
  once it has read `-q` and `UMBRA_LOG`.
- The tests of the libraries see what they log and report through sinks of
  their own (`tests/core/diagnostics_capture.h`) rather than by capturing
  stderr. The presentation is tested against the app's sinks, in
  `tests/umbra/`.
