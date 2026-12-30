# umbra stats shows a run's report

Revised by docs/adr/0080-umbra-stats-draws-a-runs-frames.md. A run of
several frames shows how its frames' times spread, with a sparkline of
each, and the frames whose time stands out, in place of a line per frame.
`--against` below is named `--compare`.

Revised by docs/adr/0081-umbra-stats-takes-the-scene.md. `umbra stats`
takes the scene, with `--render-settings` and `--root`, in place of a run
directory or a stats file. It joins every run of the settings, and the
render ends with the command for its scene. The base of a comparison is
given by `--compare`, `--compare-render-settings` and `--compare-root`.

Revised by docs/adr/0102-umbra-stats-names-the-frames-to-look-at-from-figures-their-writer-measures.md. Under the spread of the frames'
times, the report names the frames to look at: black, with samples dropped,
or sat out by a device.

This decision builds on docs/adr/0023-phases-are-timed-and-reported.md and
docs/adr/0030-a-run-writes-into-its-own-directory.md. Under them, every
render writes one `stats.<frame>.json` per frame into its run directory. It
also has the nlohmann/json bridge
(docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md) read JSON. The
bridge used to write JSON and never parse it.

## Why

A render ends with each frame's summary and the cluster map. They give the
render's time, the slowest sync and commit, peak memory, and each render
node's and device's passes. The stats report holds much more: each phase's
time and work, each product's file, each render node's load, sync by prim
type, films and system, and each device's commit and batches. A person reads
all that only through `jq`, one field at a time, with the field names of
`apps/umbra/diagnostics.md` at hand.

The figures could instead be printed at the end of every render. But a
render's end is read at a glance, and ADR 0023 keeps its lines short. A
render on a farm also ends in a log that nobody watches. The figures are
needed later, when someone asks why a frame took as long as it did.

## The decision

`umbra stats <run directory>` reads the run's stats files and shows them,
on stdout:

- the run: its scene, its render settings and umbra's build;
- for a run of one frame, or with `--frame`, the frame's detail: its time
  split by phase, each product, each render node and each device;
- for a run of several frames, the run's totals by phase, its slowest
  frame and its largest peak memory, then one line per frame. The totals
  also sum the IO: the loads' and the writes' time blocked and bytes, on
  the disk and over network mounts, and the bytes received in films;
- the hints the frames fired, each once.

Each line holds one figure, or one subject with its qualifiers, as the
frame summary and the cluster map do. A load's or a write's IO line gives
its rate: the bytes it moved over its time blocked on IO. The films line
gives the bytes received over the render's time. Bytes alone do not tell
whether a disk or a link is the bottleneck. The numbers are formatted as
the log formats them (`include/umbra/core/number_format.h`). `--node` keeps one
render node of the frame. `--json` writes the frames' reports joined into
one object, with the totals, for a script.

The command takes a single stats file too. It reads files of the schema it
writes, and refuses any other schema by name. It needs no scene, no device
and no library but the JSON bridge. So it runs anywhere umbra runs,
on any machine that holds the run directory.

`--against=<base run directory>` compares the run with a base run, to
tell whether a change made the render faster or slower. Frames are matched
by their time code, and devices by their name, summed over the render
nodes. Each figure shows the run's value, then the base's and the change in
percent. A `*` marks a phase of a second or more that changed by more than
5%, beyond the noise of one render. The IO figures compare the same way,
without a mark. A base of another scene or other render settings gets a
warning, and the comparison goes on. `--json` writes both runs' identities
and totals, and each frame's pair of figures.

A render that wrote any stats file ends with one line that names the
command. A run of one frame names its stats file, and a run of several
names its run directory, whose totals only it shows:

```text
Stats: umbra stats renders/cornell_box/final/default/stats.json
Stats: umbra stats renders/shot010/final/1-24
```

The nlohmann/json bridge parses JSON into umbra's JSON value. It still
writes JSON as before. Parsing keeps an object's members in their order,
and integers apart from floating-point numbers. A text that is not JSON
fails with nlohmann's message, which names the line and column at fault.

**The marks.** On a terminal, the figures that say something waited or went
wrong are drawn in reverse video, the mark of
docs/adr/0074-the-progress-shows-the-machines-io.md. About forty lines for a
frame do not say where to look. A figure is marked in three cases:

- It is a wait of 25% of its phase or more, in a phase of 1 s or more. The
  waits are a device's `waiting`, against the frame's render; the time a load
  or a write was blocked on IO, against that load or write; and a render
  node's `memory stalled` and `throttled`, against its time on the frame.
- It says that something went wrong: a lost render node, a device that sat
  out, or passes returned.
- A hint names it, whatever its share.

A value that is high and normal is never marked: the shares of the render, the
denoise and the write, the memory, and the throughputs. The report is static,
so the one threshold needs no hysteresis.

The totals of a run and a comparison follow the same rule. The time blocked on
IO, summed over loads or writes, is marked by its share of their summed time,
when they took 1 s or more on average. So many short writes earn no mark by
adding up. A device's `waiting` in a comparison sums the devices of that name on
every render node. It is marked when one of them would be on its own.

The text gives as the time blocked the larger of the pressure stall information
and the sampled waits, as the hints do
(docs/adr/0076-waits-on-fuse-mounts-are-sampled-from-system-calls.md). `--json`
keeps both apart. Two render nodes on one host have the same name in a hint. Its
figures tell which one it is about, and it marks nothing when they cannot.

Through a pipe or into a file, the text has no escape sequence. `NO_COLOR`
leaves the marks, as in the progress.

**Checkpoints and slowed clocks.** The text shows the checkpoints that the
coordinator node wrote, and how long heat or a power cap slowed a device down,
with the reason. The stats file holds both, and a hint about one of them names
a figure that the text would not show otherwise. Neither adds a line when
there is nothing to say.

- One frame shows both. `--node` leaves out the checkpoints, which are the
  coordinator node's.
- The totals of a run sum the checkpoints. The totals have no line per device,
  so the slowed clocks do not show there.
- A comparison shows the slowed clocks, which explain why a device became
  slower. It leaves out the checkpoints: their number follows how long a run
  lasts, and not how fast it is.

The checkpoints are the periodic ones, written while the render goes on. The one
that a run writes as it suspends or fails comes after its last report, so no
stats file holds it.

The checkpoints' time blocked on IO is marked as that of a write is. Slowed
clocks are marked whenever they show. The totals in `--json` do not change.

## Considered options

- **Print every figure at the end of each render.** It turns the end of a
  render into pages of figures that a glance cannot take in. It also shows
  nothing of a run that has already ended.
- **A `--stats` option of `umbra render`.** ADR 0039 removed `--stats`,
  since every run writes its report. The option would come back only to
  print, and only for the run it renders.
- **A script beside umbra, in Python.** The release image has no Python
  (docs/adr/0005-releases-are-a-chiseled-image.md). The figures would
  also be formatted unlike the log's.
- **Rebuild the coordinator's frame reports from the files, and reuse the
  cluster map.** A reader of every field of the report, kept in step with
  its writer, costs more than the presentation it would feed. The command
  reads the fields it shows, and skips those that are absent or null.

- **Compare the runs with `diff` over the text of each.** Every line
  differs a little between two renders, so `diff` shows them all. It gives
  no change in percent, and matches no frame or device by name.

## Consequences

- A person reads a run's figures without `jq` and without the schema at
  hand, on the coordinator's machine or anywhere the run directory is
  copied.
- A change to umbra is measured on a scene by rendering it before and after,
  then comparing the two run directories. Only runs of the same schema
  compare.
- The command is a reader of the report. A change to the schema changes the
  command in the same pull request, and its tests catch a field it no
  longer finds.
- The JSON bridge reads as well as writes. Its value is the one tree for
  both.
