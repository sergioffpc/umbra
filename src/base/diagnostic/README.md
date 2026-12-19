# diagnostic

The `diagnostic` module reports what umbra does: the messages of the log,
and the progress of each phase of its work. It reports to the sinks
installed at run time, and presents nothing itself. `apps/umbra` installs
the sinks, and decides how the user sees each report
(`docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md`). The
module also formats the numbers and the plurals that the reports show.

The module depends on `core` and `quantity`. Every module that logs or times
a phase depends on it.

Public headers (`include/umbra/base/diagnostic/`):

- Reports:
  - `log.h`: the messages the libraries log. Each message has a level and
    a component, and a threshold for each component filters it. The
    `UMBRA_LOG_*` macros format a message only when its level is enabled.
    Each enabled message goes to the sink installed at run time, and
    nowhere without one.
  - `log_hook.h`: a log through a function handed over at run time, with
    the threshold it applies. It is header-only. The GPU module and the
    bridges linked into it link no umbra module, so they log through this
    hook.
  - `progress.h`: the progress of each phase of umbra's work
    (`docs/adr/0023-phases-are-timed-and-reported.md`). Any thread counts
    it without allocating or locking. Each phase measures its time once,
    and reports it with its sizes when it finishes. A size is a count, or
    a size in bytes. The phase reports its
    begin and end to the sink installed at run time, and the sink reads
    its counters meanwhile. Without a sink, the phase only times itself. A
    notice that must stay in view, such as a cancel's countdown, goes to
    the same sink.
- Formatting, host-only:
  - `number_format.h`: the durations, rates and counts umbra shows on
    stderr. The output is the same in every locale. A size in bytes writes
    itself (`include/umbra/base/quantity/quantity_format.h`). From a minute
    on, `quantity` writes a duration.
  - `plural.h`: the words of a count in the logged messages: "1 mesh",
    "3 meshes".

The tests are in `tests/base/diagnostic/`. `diagnostics_capture.h`, beside
them, holds the sinks that a test installs to see what a library reports.
`LogCapture` records the messages, and `ProgressCapture` the events of the
phases and the notices. The tests of other modules link it as
`umbra_base_diagnostic_test_support`.
