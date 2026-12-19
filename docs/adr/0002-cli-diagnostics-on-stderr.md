# Diagnostics go to stderr, one line each; debug and trace on demand

Revised by docs/adr/0023-phases-are-timed-and-reported.md: the rules of ADR
0023 replace this record's rules for durations and counts on stderr. Those
are in the paragraph on the numbers on stderr.

Revised by docs/adr/0069-quantities-carry-their-unit.md: a size is written
by the formatter of its unit, with three significant digits and no trailing
zeros (`6.21 GiB`, `512 MiB`). That replaces this record's one decimal for
sizes, in the paragraph on the numbers on stderr.

Revised by docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md:
the rules below for what the user sees on stderr stay, and are the rules of
`apps/umbra`. `core` reports the messages and the phases through sinks, and
writes nothing. The app's sinks do the writing:

- they format the lines;
- they draw the progress line, and keep the log lines above it;
- they open the files `UMBRA_LOG` names.

Where this record says the logger or the progress is in `core`, or shares
its writer, read the app's sinks.

umbra is a command-line program. Results go to stdout, and only results, so
that they can be piped. Diagnostics go to stderr, one line each, as plain
text:

```
fatal: cannot open 'scene.usda': No such file or directory
error: unknown device 'gpu3'; run umbra devices to list them
warning: /World/Lamp: unsupported light type 'PortalLight', ignored
Rendering 1920x1080 on cpu0, gpu0
debug: usd: stage opened in 120 ms (3 layers)
12:34:56.789012 src/gpu/module.cc:161   trace: gpu: frame 12: 4096 spp, 38.2 ms
```

The levels are fatal, error, warning, info, debug and trace. Fatal is the
error umbra gives up on, and umbra exits after it. Fatal errors, errors and
warnings are prefixed with their level. Info is what umbra tells the user
about its work, without a prefix. All four are always shown, but `-q` shows
errors only.

Debug and trace are the details of umbra's work and of its libraries, for
someone diagnosing a problem. The libraries' details include their versions
and the devices they found. Debug and trace lines are prefixed with their
level and their component. They are shown only when the `UMBRA_LOG`
variable asks for them, for every component or per component. For example,
`UMBRA_LOG=debug,gpu=trace` shows debug messages from everything and trace
messages from `gpu`. `umbra -h` says so. A trace line starts with two
fields, and its message starts at column 40:

- the local time, to the microsecond;
- the source line the message comes from, relative to the repository.

An entry of `UMBRA_LOG` can end with a destination for the debug and trace
messages it enables. The destination is one of:

- a file descriptor from 2 to 9 (`UMBRA_LOG=debug:3`);
- the absolute path of a file the messages are appended to
  (`UMBRA_LOG=gpu=trace:/tmp/gpu.log`).

A destination that cannot be opened stops umbra before any work starts.

The logger is umbra's own, in `core`, on `std::format`. The format above
needs none of what logging libraries add: sinks, rotation, asynchronous
queues. Those libraries' default formats are those of servers, with
timestamps and thread ids on every line. The logger formats a message in
full and writes it with a single `write`. Lines from parallel tasks then do
not interleave. A disabled level costs one comparison, and the logger does
not format its arguments.

Debug is compiled into release builds. A user can then be asked to run with
`UMBRA_LOG=debug` and send the output. Trace is meant for hot loops, such as
per frame or per kernel. It exists only in debug builds. Asking for it on a
release build says so.

Errors stay values (`std::expected<T, Error>`). An operation that fails
returns its `Error` and does not log it. The caller that gives up reports
the error once, as `fatal:`. umbra exits with 0 on success, 1 on failure
and 2 on a usage error.

When a render starts, umbra shows on stderr the devices it renders on
(docs/adr/0004-render-devices.md), one line each. They form a block of
their own rather than log lines, as `ffmpeg` shows its banner:

```
umbra version 0.1.0 (Release, x86-64-v3)
  cpu0  AMD Ryzen Threadripper PRO 3975WX, 64 threads
  gpu0  NVIDIA GeForce RTX 5070 Ti, 15.5 GiB
```

umbra shows the block by default, since what a render runs on explains its
speed and its output. `-q` hides it. The block is not a diagnostic: it has
no level, and `UMBRA_LOG` does not filter it. It goes to stderr, so stdout
keeps only results. The details of the hardware are the output of
`umbra devices`.

After that block, umbra shows the progress of its work on stderr, one line
per phase:

```
Loading stage: 100% (3/3 layers), 0.4 s, done.
Syncing scene: 100% (6/6 prims), 0.1 s, done.
Compiling shaders:  75% (9/12 shaders) | 6.1 shaders/s, ETA 0.5 s
```

A progress line has these forms:

- While the phase runs, the line is
  `<Phase>: <percent>% (<done>/<total> <unit>)`. When the phase measures a
  rate, the line goes on after ` | ` with the throughput and the time left.
- A phase that does not know its total yet shows `<Phase>: <done> <unit>`
  until it does.
- When the phase ends, its line becomes
  `<Phase>: 100% (<total>/<total> <unit>), <elapsed>, done.` The next phase
  starts on a new line.
- A phase that fails ends its line with `, failed.`. The `fatal:` line
  that says why follows.

On a terminal, umbra redraws the line of the current phase in place, with a
carriage return. It redraws at most every 100 ms, and cuts the line to the
terminal's width. A log line printed during a phase clears the progress
line. The same `write` then draws the progress line again below the log
line.

When stderr is not a terminal (CI, `2>file`), the progress lines change:

- A phase writes its line each time its work reaches a further 10%, then
  its `done.` line.
- The lines have no carriage returns, no throughput and no time left.
- umbra checks the work every 100 ms. A phase that passes several tenths in
  that time writes one line for them. A phase shorter than that writes only
  its `done.` line.
- A phase without a total writes nothing until it has one.

`-q` hides the progress, as it hides the start block. Like the start block,
progress has no level, and `UMBRA_LOG` does not filter it.

The numbers on stderr follow one set of rules:

- Durations are in seconds with one decimal under a minute (`38.2 s`), then
  `m:ss`, then `h:mm:ss`.
- Rates have an SI prefix and one decimal (`3.1 Gsamples/s`).
- Sizes have a binary prefix and three significant digits, with no
  trailing zeros (`6.21 GiB`, `512 MiB`).
- Counts are in full up to 10 000. Above that, they have three significant
  digits and k, M or G (`1.24M prims`).

The numbers always use a decimal point, whatever the locale.

## Consequences

- The libraries umbra uses report through their own channels. umbra
  initializes each library explicitly at startup, in its bridge in
  `src/ext/`, right after the logger. The bridge routes the library's
  diagnostics into the logger under its component:

  | Library | Channel | Component |
  |---|---|---|
  | OpenUSD | a `TfDiagnosticMgr::Delegate` | `usd` |
  | OSL | an `OIIO::ErrorHandler` | `osl` |
  | OpenColorIO | `OCIO::SetLoggingFunction` | `ocio` |
  | OpenSubdiv | its error and warning callbacks | `osd` |
  | Embree | its device error function | `embree` |
  | OptiX | the log callback of its device context | `gpu` |

  Otherwise the libraries print to the terminal in their own formats, and
  `-q` cannot silence them. A library that fails to initialize stops umbra
  with an error before any work starts. `UMBRA_LOG=debug` lists the version
  of each library.
- The GPU module, loaded with `dlopen`, keeps no logging state of its own.
  The loader passes it a log callback and the current level through
  `ModuleApi`.
- Progress is not a log message, but it shares the logger's writer on
  stderr. Log lines and the progress line then never interleave.
- An atomic counter counts a phase's work. The render threads update it on
  the hot path without allocating or locking
  (docs/adr/0003-no-allocations-on-the-hot-path.md). A timer thread of the
  phase formats and writes the line. That thread sleeps between updates and
  does no parallel work. It is therefore not a task for the oneTBB pool
  (docs/adr/0001-onetbb-thread-pool.md), whose workers it would hold.
