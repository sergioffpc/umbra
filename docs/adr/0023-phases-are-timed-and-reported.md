# Phases are timed and reported, in the log and in a report

Later decisions revise this one:

- docs/adr/0030-a-run-writes-into-its-own-directory.md. `--stats` takes no
  file. It writes one `stats.<frame>.json` per frame in the run's
  directory, beside the frame's images. Each file holds the one JSON object
  that was a line of the JSON Lines report below. Each file is written
  whole, then renamed into place.
- docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md. Every
  run writes its report, and `--stats` is gone.
- docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md.
  `ProgressPhase` still measures each phase's time once, in `core`. It
  reports the time to a sink. The sink of `apps/umbra` writes the phase's
  line.
- docs/adr/0069-quantities-carry-their-unit.md. A size is written by the
  formatter of its unit, with three significant digits and no trailing
  zeros (`3.52 GiB`, `512 MiB`), not with one decimal.
- docs/adr/0076-waits-on-fuse-mounts-are-sampled-from-system-calls.md.
  `blocked_seconds` misses a wait on a FUSE or virtiofs mount. The load,
  each write and each checkpoint gain two sampled times beside it,
  `sampled_disk_blocked_seconds` and `sampled_network_blocked_seconds`.

This decision settles how umbra measures the phases of a render and reports
them. It reports them in two places:

- on stderr, at the levels of docs/adr/0002-cli-diagnostics-on-stderr.md;
- in a JSON Lines report written to a file.

It revises ADR 0002's rules for durations and counts on stderr. It keeps
ADR 0002's rules for rates and sizes. It covers the devices of one machine
(docs/adr/0013-devices-render-from-their-own-memory.md). Their sample
passes, films and merge are those of
docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md. It also
covers the devices of other machines
(docs/adr/0022-remote-devices-are-reached-over-tcp.md).

The phases of a render (GLOSSARY.md) are loading the stage, the sync and
the commit. Each render product then has its render, merge, denoise and
write. Until this decision, `ProgressPhase` (core) wrote one line with its
time for loading the stage, the sync, the render and the denoise. The
commit, the merge and the write had no line. Nothing summed a frame, broke
a phase down by device, or wrote figures a program could read.

A user wants to judge where a render spends its time, its memory and its
network. For that, the user needs each phase's time and how much work it
was. A script comparing runs needs the same figures in a form it can
parse.

## Contents

- [The frame statistics](#the-frame-statistics)
- [info: one line per phase a user notices](#info-one-line-per-phase-a-user-notices)
- [debug and trace](#debug-and-trace)
- [ProgressPhase writes the lines and measures the time](#progressphase-writes-the-lines-and-measures-the-time)
- [The report](#the-report)
- [Memory](#memory)
- [Numbers in the log](#numbers-in-the-log)
- [Load and write measure the time blocked in IO](#load-and-write-measure-the-time-blocked-in-io)
- [The cost](#the-cost)
- [Considered options](#considered-options)
- [Consequences](#consequences)

## The frame statistics

One type holds the figures of a frame: the frame statistics, owned by the
render delegate. The log and the report both read it, so they can never
disagree. The frame statistics hold, for the frame and for each of its
render products:

- each phase's time;
- the sizes that say how much work the phase was, per device;
- the host's peak RSS.

For each worker of a distributed render, the frame statistics hold the
bytes sent and received and the time on the data connection. They hold
these apart from the worker's own work: the copy into its devices' memory,
their acceleration structures and their render. They hold them for the
commit and at the end of each render product, where the worker sends its
film. The time on the network and the time of the work call for different
remedies: a faster link, or faster or more devices. So they are kept
apart.

## info: one line per phase a user notices

A phase has an info line when its time is noticeable to whoever renders.
Loading the stage, the sync, the commit, the render, the denoise and the
write have one. A phase's line is its progress line (ADR 0002). It ends as
`done.` with the phase's time and sizes. Like info, it is shown by default
and hidden by `-q`. It keeps no level of its own.

The line carries at most two or three sizes that say how much work the
phase was, in triangles, bytes or pixels. The commit, for instance, says
how many devices it reached and the bytes they hold after it. For remote
workers it also says the bytes it sent over the network. More figures would
turn a line a user reads at a glance into a table.

The merge of the films takes milliseconds, a fixed cost per pixel and per
device. It has no info line. Its time appears only at debug and in the
report. The summaries below do not name it either, though their totals
include it.

Each frame ends with one info line, its summary. The summary holds:

- the frame's total time;
- the time of each phase that has an info line, summed over the frame's
  render products;
- the host's peak RSS.

A render of more than one frame ends with one more info line. That line
holds:

- the render's total time, from the start of loading the stage to the end
  of the last write;
- the time of loading the stage;
- each other phase's mean time per frame;
- the peak RSS.

That line is not in the report, since a script can compute it from the
frames' lines.

`-q` hides the phases' lines and the summaries, as it hides the progress
(ADR 0002).

Illustrative output, at info, of a render of two frames with one product on
three devices, two of the coordinator's and a remote worker's:

```
Loading stage: 100% (3/3 layers), 412 ms, 1,204 prims, done.
Syncing scene: 100% (1,204/1,204 prims), 2.31 s, 18.4M triangles, done.
Committing scene: 100% (3/3 devices), 3.12 s, 3.5 GiB, 3.4 GiB sent, done.
Rendering beauty.exr: 100% (1,024/1,024 spp), 1 min 12 s, 2,073,600 pixels, done.
Denoising beauty.exr: 100% (2,073,600/2,073,600 pixels), 845 ms, done.
Writing beauty.exr: 100% (1/1 files), 96 ms, 31.6 MiB, done.
Frame 1001: 1 min 19 s (sync 2.31 s, commit 3.12 s, render 1 min 12 s, denoise 845 ms, write 96 ms), peak RSS 9.8 GiB
...
Frame 1002: 1 min 13 s (sync 184 ms, commit 61 ms, render 1 min 12 s, denoise 851 ms, write 94 ms), peak RSS 9.8 GiB
Rendered 2 frames in 2 min 33 s (load 412 ms; per frame: sync 1.25 s, commit 1.59 s, render 1 min 12 s, denoise 848 ms, write 95 ms), peak RSS 9.8 GiB
```

## debug and trace

debug shows each phase broken down per device and per render product:

- the bytes each device counts in its render data;
- the acceleration structures each device kept, refit and rebuilt, and the
  time each took;
- the sample passes each device rendered;
- the network figures of remote workers.

trace shows only the detail of each object or iteration: each diced prim,
each batch of passes.

No figure needed to judge a render's performance lives only at trace.
Trace exists only in debug builds (ADR 0002). Performance is judged on
release builds.

Illustrative output, at debug (`UMBRA_LOG=debug`), of the commit and the
render of a product on a CPU device, a GPU and a remote worker:

```
debug: device: commit cpu0: 1.2 GiB held; 412 structures kept, 3 refit, 1 rebuilt in 210 ms; TLAS 4 ms
debug: device: commit gpu0: 2.3 GiB held; 412 structures kept, 3 refit, 1 rebuilt in 31 ms; TLAS 1 ms
debug: device: commit render02: sent 3.4 GiB in 1.70 s; worker 1.40 s (copy 310 ms, structures 1.09 s)
debug: device: render beauty.exr cpu0: 96 passes in 1 min 11 s
debug: device: render beauty.exr gpu0: 416 passes in 1 min 11 s
debug: device: render beauty.exr render02: 512 passes, worker 1 min 10 s; sent 12 KiB, received 47.5 MiB in 420 ms
debug: device: merge beauty.exr: 3 films, 38 ms
```

## ProgressPhase writes the lines and measures the time

`ProgressPhase` keeps writing each phase's info line. It receives the
phase's sizes when the phase finishes. It hands the time it measured to the
frame statistics. The merge has no info line, so a `ProgressPhase` that
writes no line times it. A phase's time is measured in one place only. So
the line, the summary and the report show the same time for it.

## The report

`umbra render --stats=<file.jsonl>` writes a report in JSON Lines. The
report has one JSON object per line and one line per frame. Each line is
written and flushed when its frame ends. So the frames already done survive
a render that is interrupted. A script can read the file while the render
goes on.

- Each line carries `"schema": 1`. Adding fields keeps the version.
  Renaming or removing a field bumps it. The README documents the schema.
- Each line also carries the time and sizes of loading the stage, which
  happens once per render. So a line alone gives the whole time a render
  took to reach its frame.
- Each line carries the run's identity: umbra's version with its commit,
  the scene, the render settings prim, and the devices with their name and
  model. Each worker's devices sit under the worker's name. Every line
  stands alone. A line cut from the file, or the lines of several runs
  concatenated, still say what they measured.
- Values are integer bytes and counts, and seconds as numbers. A field's
  name gives its unit (`…_bytes`, `…_seconds`).
- The file is truncated when the render starts. Once umbra can resume, a
  render that resumes an earlier one appends to it.
- The report goes to a file, never to stdout. Stdout carries only results
  (ADR 0002).

One illustrative line, wrapped here for reading (in the file it is one
line):

```json
{"schema": 1,
 "run": {"umbra": "0.1.0", "commit": "a027d35", "scene": "shot.usda",
         "settings": "/Render/Settings",
         "devices": [{"name": "cpu0", "model": "AMD Ryzen Threadripper PRO 3975WX"},
                     {"name": "gpu0", "model": "NVIDIA GeForce RTX 5070 Ti"}],
         "workers": [{"name": "render02",
                      "devices": [{"name": "gpu0", "model": "NVIDIA GeForce RTX 5090"}]}]},
 "load": {"seconds": 0.412, "layers": 3, "prims": 1204,
          "blocked_seconds": 0.301, "major_faults": 10496,
          "read_bytes": 42991616, "written_bytes": 0},
 "frame": 1001, "seconds": 78.6, "peak_rss_bytes": 10522669875,
 "sync": {"seconds": 2.31, "prims": 1204, "triangles": 18400000},
 "commit": {"seconds": 3.12,
            "devices": [{"name": "cpu0", "seconds": 0.21, "held_bytes": 1288490188,
                         "structures_kept": 412, "structures_refit": 3,
                         "structures_rebuilt": 1},
                        {"name": "gpu0", "seconds": 0.031, "held_bytes": 2469606195,
                         "structures_kept": 412, "structures_refit": 3,
                         "structures_rebuilt": 1}],
            "workers": [{"name": "render02", "sent_bytes": 3650722201,
                         "received_bytes": 0, "network_seconds": 1.7,
                         "work_seconds": 1.4}]},
 "products": [{"file": "beauty.exr", "pixels": 2073600,
               "render": {"seconds": 72.0,
                          "devices": [{"name": "cpu0", "passes": 96},
                                      {"name": "gpu0", "passes": 416}],
                          "workers": [{"name": "render02", "passes": 512,
                                       "sent_bytes": 12288,
                                       "received_bytes": 49807360,
                                       "network_seconds": 0.42,
                                       "work_seconds": 70.4}]},
               "merge": {"seconds": 0.038, "films": 3},
               "denoise": {"seconds": 0.845},
               "write": {"seconds": 0.096, "bytes": 33135820,
                         "blocked_seconds": 0.001, "major_faults": 0,
                         "read_bytes": 0, "written_bytes": 33136640}}]}
```

## Memory

umbra reads the host's peak RSS once at the end of each frame. It goes in
the frame summary and the report. Each device reports the bytes its own
allocations hold after the commit, at debug and in the report. Both are
properties of umbra's work alone. So two runs of the same scene give
comparable figures.

umbra does not report system-wide figures, such as the free memory of the
host or of a GPU (`cudaMemGetInfo`). They depend on the other processes of
the machine, and would not compare between runs.

## Numbers in the log

The numbers of the log follow these rules. Core owns them, next to
`FormatDuration`.

- **Times.** Below 1 s they are in `ms` (`845 ms`). Up to a minute they are
  in `s` with two decimals (`2.31 s`). Then they are in minutes and seconds
  (`1 min 12 s`). From an hour they are in hours and minutes (`2 h 5 min`).
  A user tells phases from milliseconds to hours apart at a glance. The two
  decimals show the changes a user measures between runs, which one decimal
  hides.
- **Sizes** in binary units, `KiB`, `MiB`, `GiB`, with three significant
  digits and no trailing zeros (`3.52 GiB`), as ADR 0002 has them.
- **Counts** in full with a comma between thousands (`2,073,600`). From 10
  million on, they use `M` or `G` and one decimal (`18.4M`). A count of
  pixels or prims stays exact up to the sizes a user checks it against.

Rates keep ADR 0002's rule. The report holds the raw values, unformatted.

## Load and write measure the time blocked in IO

A slow load may be OpenUSD parsing and composing, or the disk delivering
the layers. A slow write may be OpenImageIO compressing, or the disk taking
the file. The remedies differ: a simpler scene, or a faster or less
throttled disk. So loading the stage and each product's write report two
more things. They report how much of their time was spent blocked in IO.
They report how much IO umbra caused meanwhile. No other phase does. The
sync, the commit, the render, the merge and the denoise read no file.

Neither phase does its own IO, so umbra cannot time the IO where it
happens. OpenUSD memory-maps a `.usdc` layer, and its reads are page faults
inside the parser. OpenImageIO writes the OpenEXR file through its own
calls. So the figures come from the kernel. umbra reads them once as the
phase starts and once as it ends. It reads them where it times the phase,
and never on a device's thread. Each figure is the growth of a counter
between the two reads:

- `blocked_seconds` is the growth of the `total`, in µs, of the `some` line
  in the `io.pressure` file of umbra's cgroup v2. That file is the pressure
  stall information (PSI) of the cgroup that `/proc/self/cgroup` names,
  under `/sys/fs/cgroup`. The figure is the wall time during which at least
  one task of the cgroup was stalled waiting for IO. A page fault waiting
  on the disk counts. A thread idle on a condition variable or waiting on a
  lock does not. The figure is absent without cgroup v2, with PSI disabled,
  or with the file unreadable. It is then `null` in the report and
  `unknown` in the log. It is never estimated from the other figures.
- `major_faults`, `read_bytes` and `written_bytes` are the growth of
  `getrusage(RUSAGE_SELF)`'s `ru_majflt`, and of its `ru_inblock` and
  `ru_oublock` times 512, over all of umbra's threads. They are umbra's own,
  whatever the cgroup holds. They say whether umbra read from the disk at
  all. A load from a warm page cache reads nothing and faults little.

The four figures go on the debug lines of the load and of each write. In
the report they go under `load` and under each product's `write`. The info
lines keep their two or three sizes.

Options considered:

- **Per-thread off-CPU time, from each thread's `schedstat`.** It counts
  every wait. So the threads of a pool that sit idle, and those that wait
  on a lock, would count as blocked as much as those that wait on the disk.
- **The kernel's delay accounting** (`taskstats`, `/proc/<pid>/task/*/stat`
  field 42). It gives each thread's time blocked on block IO exactly. It is
  off by default since Linux 5.14. Turning it on (`delayacct` at boot, or
  `kernel.task_delayacct`) needs root.
- **Wrapping the IO itself**, through an Ar asset of OpenUSD's and an
  IOProxy of OpenImageIO's, timing each read and write. OpenUSD reads a
  memory-mapped `.usdc` by page faults, not by the asset's reads. So the
  wrapper would miss the load's IO where it matters most.

Consequences:

- Outside a container, umbra's cgroup is the user's session (a
  `user.slice` scope). So the IO of other processes of the session, stalled
  in the same span, counts in `blocked_seconds` too. In a container the
  cgroup is the container's, and the figure is umbra's own. The README says
  so, beside the figures.
- Without PSI the blocked time is missing, not zero. A script must tell
  `null` from `0`. The other three figures are always present.
- `written_bytes` counts a file's pages as they are dirtied in the page
  cache, before the kernel writes them back. So a write can show its whole
  file written and almost no time blocked. The disk was waited on later, or
  never by umbra.

## The cost

A phase costs two reads of the clock, at its start and its end. The load
and each write also read their cgroup's `io.pressure` and `getrusage`
twice. The device sums the counts of each batch, such as its passes, in its
own memory. umbra reads them after the render. Nothing is added to the hot
path (docs/adr/0003-no-allocations-on-the-hot-path.md). No device reads
another's memory to count (ADR 0013).

## Considered options

- **Only the log.** A script comparing runs would parse lines written for
  people, whose wording and formats change.
- **Only the report.** A user would need a file and a tool to see where a
  render spent its time.
- **Performance figures at trace.** Trace is compiled only in debug builds,
  which run far slower than release builds. So the figures would not be
  those of a real render.
- **One JSON document written at the end.** A render interrupted after
  hours would leave nothing. A script could not follow a render as it goes.
- **A header line with the run's identity, and frames' lines without it.**
  A line cut from the file, or the files of several runs concatenated, would
  no longer say what they measured.
- **Appending to an existing file.** A file run twice would mix two renders
  of the same scene without any mark between them. Truncating keeps one
  file per render. Only a resumed render appends, since it continues the
  same render.
- **System-wide memory figures.** They measure the machine, not the render.
  They change with whatever else runs on it.
- **A second mechanism writing lines beside `ProgressPhase`.** Two writers
  would time the same phase twice, and could show two times for it.

## Consequences

- `ProgressPhase` measures every phase's time once. The info line, the
  frame summary and the report all show that time.
- The rules above replace ADR 0002's rules for durations and counts.
  `0.4 s` becomes `412 ms`, and `1:05` becomes `1 min 5 s`. A count of
  12,345 shown as `12.3k` is shown as `12,345`.
- The commit and the write get a progress line of their own. The sync's
  line no longer ends once the devices have committed. It ends before the
  commit starts.
- The report's schema is a contract. Renaming or removing a field bumps
  `schema`. The README documents every version a script may meet.
- Each line of the report repeats the run's identity. So the file grows by
  a few hundred bytes per frame.
- The peak RSS is the peak since umbra started. So a frame's figure never
  falls below an earlier frame's.
- Each device counts the bytes of its own allocations. So a device that
  allocates through a library (Embree, OptiX) must ask the library for them
  or count them where it allocates.
