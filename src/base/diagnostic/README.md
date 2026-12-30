# diagnostic

The `diagnostic` module is how umbra's libraries say what they do. They log
messages, and they report the progress of each phase of their work. The
module also writes the numbers, the plurals and the lists of words that those
reports show.

The module shows nothing itself. It hands each report to a sink, an object
that the program installs as it starts. `apps/umbra` installs the sinks that
write on the terminal, and decides how the user sees each report
(`docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md`). Without
a sink, nothing is shown.

The module depends on `core` and `quantity`. Every module that logs or times
a phase depends on it.

Public headers (`include/umbra/base/diagnostic/`):

- Reports:
  - `log.h`: the log. Each message has a level and a component. A filter
    decides which messages are wanted, and the sink receives those. The
    `UMBRA_LOG_*` macros format a message only when it is wanted.
  - `log_hook.h`: a log for the GPU module and the bridges linked into it.
    They link no module of umbra, so umbra hands them a function to log
    through. It is header-only.
  - `progress.h`: the phases of umbra's work, how any thread counts their
    progress without allocating or locking, and the one time that umbra
    measures for each (`docs/adr/0023-phases-are-timed-and-reported.md`). It
    also holds the notices that must stay in view, such as the countdown of a
    cancel.
- Formatting, host-only:
  - `number_format.h`: the text of a duration, a rate and a count. It is the
    same in every locale. A size in bytes writes itself
    (`include/umbra/base/quantity/quantity_format.h`).
  - `plural.h`: the word that follows a count in a message: "1 mesh",
    "3 meshes".
  - `word_list.h`: a list of words in a message: "color, albedo and
    normal".

The tests are in `tests/base/diagnostic/`. `diagnostics_capture.h`, beside
them, holds the sinks that a test installs to see what a library reports.
`LogCapture` records the messages, and `ProgressCapture` the events of the
phases and the notices. The tests of other modules link it as
`umbra_base_diagnostic_test_support`.
