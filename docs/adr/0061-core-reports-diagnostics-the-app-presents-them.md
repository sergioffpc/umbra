# Core reports diagnostics; the app presents them

Revised by docs/adr/0075-modules-are-grouped-by-component.md, by name: `diagnostic`,
a module of `base`, holds what this decision gives `core`.

This decision revises docs/adr/0002-cli-diagnostics-on-stderr.md. Its rules
for what the user sees on stderr stay as they are. They are now the rules of
`apps/umbra`, not of `core`. ADR 0023 measures each phase's time once
(docs/adr/0023-phases-are-timed-and-reported.md), and that measurement stays
in `core`. This decision also revises ADR 0023 on what writes each phase's
line: the app's sink writes it, not `ProgressPhase`.

`core` is the bottom layer of umbra's libraries. Yet it also owned how the
command line presents its diagnostics. `ProgressPhase` counted and timed each
phase, which the libraries need. It also drew the progress line on stderr:

- it detected the terminal;
- it redrew the line in place every 100 ms, or wrote one every 10%;
- it worded `done.` and `failed.`, the rate and the time left;
- it kept the suffix that a cancel's countdown ends the line with.

The log formatted each message and wrote it on stderr above the progress
line. The log also opened the files `UMBRA_LOG` names. Only `apps/umbra`
configured either. How a command-line program presents itself is the app's
concern. The libraries (`delegate`, `coordinator`, `device`, `render`,
`movie`) only need to report what happened.

## The decision

The progress and the log are split the same way. What the libraries call and
depend on stays in `core`. It reports events through a sink installed at run
time, as `core::LogHook` already did for the GPU module. The sink is
everything about presentation, and it is the app's.

- **Stays in `core`.** `ProgressPhase` counts the work with an atomic
  counter, without allocating or locking
  (docs/adr/0003-no-allocations-on-the-hot-path.md). It reads the clock at
  its start and end, and hands back the phase's time. It reports to a
  `ProgressSink` that it began. It then reports that it finished, with its
  time and sizes, or that it failed. A phase that runs beside the one shown
  begins only once its line may show. A notice that must stay in view while
  it holds, such as the countdown of a cancel, is reported apart
  (`SetProgressNotice`). The log keeps the `UMBRA_LOG_*` macros, the levels,
  the components and the per-component filter. The filter formats a message
  only when its level is enabled. The log hands each enabled message,
  unformatted, to a `LogSink`.
- **Moves to `apps/umbra`.** The sinks move:
  - writing on stderr and detecting the terminal (`stderr_output.h`);
  - the progress line, drawn in place or every 10%, and its wording of done,
    failed, rate and time left (`progress_output.h`);
  - the notice, as a suffix of the line drawn in place or as one line
    elsewhere (`progress_output.h`);
  - the format of a log line, keeping log lines above the progress line,
    parsing `UMBRA_LOG` and opening its destinations (`log_output.h`).

  `ConfigureProgress` and `ConfigureLogging` are the app's.
- **Without a sink nothing is written.** A library used without the app, or
  in a test, draws and writes nothing. Every phase is still timed. No level
  is enabled without a log sink, so no message is formatted either.
- **A phase advances by being read.** The sink reads the phase's counters at
  its own pace, from a thread of its own, between the phase's begin and end.
  A report per `Add` would put a call through the sink on the hot path.

## Considered options

- **Keep it all in `core`.** The libraries would keep depending on the
  terminal and on a format written for people. A test of a library would see
  its diagnostics only by capturing stderr.
- **Function pointers, as `LogHook`.** A sink of progress keeps state per
  phase: its timer thread and the tenths written. An interface groups the
  events of one kind. `LogHook` stays as it is, for the GPU module, which
  links no umbra module. The GPU module's messages reach the app's sink
  through `core::LogAt`.
- **A timer thread in `core` reporting each advance.** The 100 ms and the 10%
  are presentation. A library without a sink would start threads for
  nothing.
- **Formatting the line in `core`, writing it in the app.** The prefixes, the
  column of a trace line and the wording of a phase are what the user sees.
  ADR 0002 decides them for the command line, not for the libraries.

## Consequences

- `umbra`'s output on stderr is unchanged, on a terminal and off it, with
  `-q` and with `UMBRA_LOG`.
- `src/core` writes nothing on stderr for the log or the progress. Only
  `UMBRA_ASSERT`'s abort (`include/umbra/core/safety.h`) writes there itself.
  It does so on purpose, since an invariant may break with the log's lock
  held.
- `apps/umbra` installs its log sink first thing in `main`, at the default
  settings, so that a usage error of the command line is shown. It installs
  the sink again once it has read `-q` and `UMBRA_LOG`.
- The tests of the libraries see what they log and report through sinks of
  their own (`tests/core/diagnostics_capture.h`). They do not capture stderr.
  The presentation is tested against the app's sinks, in `tests/umbra/`.
