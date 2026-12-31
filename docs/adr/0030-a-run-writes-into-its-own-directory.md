# A run writes into its own directory

This decision was revised for render farms (#547):

- The run directory carries the run's frames,
  `<root>/<scene>/<settings>/<frames>/`.
- The report of `--stats` is a file per frame.
- `umbra encode` joins the frames of every run directory of a scene and
  settings.

The sections below say so where they changed. The section "Render farm
tasks share a root" gives why.

The default root was `renders/` until #1082, which named it `output/`.

The option that chooses the settings was revised by #1139. It was
`--settings=<prim>`, the prim's path. It is `--render-settings=<name>`, the
prim's name, the same name the run directory carries. umbra finds the one
RenderSettings prim of that name, and refuses a name that no prim or
several prims have.

How a completed run is told from another was revised by #1335. A run killed
before its first checkpoint leaves none, so a missing checkpoint does not
show that a run completed. The run directory must also hold every frame that
its name gives. `umbra encode` refuses a run that lacks one, a cancelled run
included, and `umbra stats` lists it among the runs not completed. No new file
marks a completed run.

Where a render product may be written was revised by #1429. A `productName`
that was an absolute path was written where it said, outside the run
directory. umbra refuses it, and a relative one that climbs out with `..`. The
presence of an image then says something of the run that its directory is of,
and never of an older one. `--root` chooses where the run directories go.

This decision is revised by
docs/adr/0098-a-crop-renders-a-rectangle-of-the-image-for-one-run.md. A run
with `--crop` writes into a run directory of its own, whose name follows the
frames with the crop: `<root>/<scene>/<settings>/<frames>.crop-<W>x<H>+<X>+<Y>/`.

This decision is revised by
docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md. The checkpoint of
each frame is `checkpoint.<frame>`, and a movie is `<scene>-<product>.mp4`.
`umbra encode` takes a run that has not completed when every frame has its
image.

This decision is revised by
docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md. Under
ADR 0039, a run directory's contents decide what a run does:

- missing or empty, the run starts;
- holding a checkpoint, the run resumes;
- holding other files, the run is refused, with an error that says to
  remove the directory.

`--overwrite`, `--resume` and `--stats` are gone, and every run writes its
report.

This decision revises:
- docs/adr/0012-umbra-is-a-hydra-renderer.md, on where a render product's
  relative name is resolved;
- docs/adr/0023-phases-are-timed-and-reported.md, on where `--stats`
  writes;
- docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md, on the name and the
  place of the checkpoint and on its options;
- docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md, on how
  `umbra encode` finds its frames and where it writes the movie.

A run of an animation writes one OpenEXR file per frame and render
product. A few hundred frames of three products make a thousand files. A
run also writes a checkpoint (ADR 0026) and a report (ADR 0023). A movie is
encoded from its frames (ADR 0028). Each of these used to land in a place of
its own:

- the products where their names said, relative to the directory umbra ran
  in;
- the checkpoint beside the first image;
- the report and the movie wherever their options pointed.

Two runs of a scene wrote over each other's frames without a word. A movie
could be encoded from the frames of two runs mixed.

## Every run has a directory, and every name in it is inferred

The run directory is `<root>/<scene>/<settings>/<frames>/`:

- `<root>` is `output/`, relative to the directory umbra runs in, or the
  directory `--root=<dir>` names. It is the one directory a user chooses.
- `<scene>` is the name of the scene's file without its extension:
  `shot010` for `shot010.usda`.
- `<settings>` is the name of the render settings prim the run uses:
  `final` for `/Render/final`. A stage without render settings, rendered
  with its implicit product, uses `default`.
- `<frames>` is the run's frames: `<first>-<last>`, then `x<step>` when the
  step is not 1. Render farm schedulers (Deadline, OpenCue, Houdini) write a
  range this way: `1-24`, `1-24x2`. The range is that of `--frames`.
  Without `--frames` it is the stage's start to end time codes, the frames
  the render renders. A whole-animation run of a stage of 1 to 240 writes
  into `1-240/`. Each time code is written as `--frames` takes it, in the
  shortest decimal that reads back to it. So the name parses back to the
  same range and step (`-5--1x0.5`). A stage with neither `--frames` nor
  time codes renders the default time alone, into `default/`.

The settings are part of a run's identity, because they choose its
products, resolution and samples. So a preview and a final render of one
scene sit side by side. The directory never depends on which settings the
stage names as its default.

The frames are part of the identity too. The checkpoint records `--frames`
and `--step`, and `--resume` refuses a checkpoint of other frames. So two
runs of other frames could never share a run directory anyway. The
directory's name now carries the same identity its checkpoint checks.

The settings' directory is the directory of the scene and settings,
`<root>/<scene>/<settings>/`. It holds the run directories and the movies
of `umbra encode`, which join them.

No option of umbra takes the path of a file. umbra infers the name of every
file a run writes. The file's place follows from the root, the scene and the
settings:

| File | Where |
|---|---|
| Each render product | Its `productName`, relative to the run directory |
| The checkpoint (ADR 0026) | `checkpoint` |
| The report of `--stats` (ADR 0023) | `stats.<frame>.json`, one per frame |
| The movie of each product (ADR 0028) | `<product>.mp4`, in the settings' directory |

The scene still names its products. A product's `productName` chooses the
subdirectories and the file name inside the run directory, as a pipeline
sets it in `UsdRender`. A `productName` that leads out of the run directory is
refused.

A frame's report is, for example, `stats.0001.json` beside
`beauty.0001.exr`. It numbers its frame as the implicit product's file
does: the whole part padded to 4 digits, the fraction kept
(`stats.0012.5.json`). A run of the default time writes `stats.json`.

The report holds the figures of all of that frame's products. It stays
self-contained, as each line of `stats.jsonl` was: the schema's version,
the run's identity, the stage's load. umbra writes it to a temporary file
beside it, `stats.<frame>.json.tmp`, then renames that over its name. So no
reader ever sees half a frame under a frame's name. A run killed while it
writes leaves at most the temporary file. Rendering a frame again, as a
resumed run does, replaces that frame's file alone. The schema's version is
3.

The checkpoint's content stays a multipart OpenEXR file, as ADR 0026
decides. Its name has no `.exr` suffix. So a glob of the run's images
(`*.exr`) never takes it for a frame. Tools that read OpenEXR recognize it
by its contents: `tev checkpoint` opens it.

The options change accordingly:

- `--root=<dir>` is new.
- `--stats` takes no value.
- `--checkpoint=<file>` and `--resume=<file>` of ADR 0026 are gone:
  `--resume` resumes from the run directory's checkpoint.
- `--checkpoint=none` becomes `--no-checkpoint`.
- `--checkpoint-interval` stays.
- `umbra encode` takes neither a pattern nor `-o` (below).

## A run directory belongs to umbra

A run starts only in an empty or missing run directory. When the directory
holds any file, umbra refuses to start. Its error names the directory and
the two ways on:

- `--resume`, which continues the suspended run whose checkpoint is there
  (ADR 0026);
- `--overwrite`, which empties the directory, then starts.

umbra keeps no list of the files a run wrote. Any file in the directory
means a run was there. `--overwrite` deletes every file in it, including
files a user put there. The README says so: the run directory is umbra's.
The module `resume` (`src/resume/`) finds the directory, refuses it or
empties it. It tells a run that has not completed by its checkpoint, or by
the frames that it lacks.

A run of several frames may have a product whose `productName` has no frame
token (`$F`, `$F4`, `$FF`). That is a usage error before anything renders.
Otherwise every frame would overwrite the last, and hours of rendering
would leave one image. A run of one frame may still name its product
without one.

## `umbra encode` reads the render settings

```
umbra encode shot010.usda [--render-settings=<name>] [--root=<dir>] [--overwrite]
```

`umbra encode` opens the stage without loading its payloads, only to read
the render settings. It finds the settings' directory as `umbra render`
does. Some subdirectories there have a name that is a range of frames, as
`umbra render` names one. Each of them is a run directory whose frames it
joins. It leaves the others alone, the `default/` of a still included.

For each product whose `productName` has a frame token, `umbra encode`
gathers the frames from every run directory. It encodes them into
`<product>.mp4` in the settings' directory, beside the run directories.
`<product>` is the product's file name without its frame token and its
extension: `beauty.$F4.exr` makes `beauty.mp4`. The frame rate still comes
from the frames' `framesPerSecond` (ADR 0028). The frames on disk say at
what rate they were rendered, whatever the stage says now.

Before encoding anything, it fails with a usage error when:

| Case | Error |
|---|---|
| The settings' directory holds no run directory of frames | Names the directory expected and the root |
| A run directory holds a `checkpoint` | The run has not completed: it is suspended, failed, or still rendering. Names it, and suggests `umbra render --resume` |
| A run directory lacks a frame that its name gives | The run has not completed. Names the directory and the first frame missing |
| A product with a frame token has no file | Names the product and the name searched for, as after a rename in the scene |
| Two run directories hold the same frame of a product | Names the frames and the two directories of each. umbra never picks one |
| Frames are missing within a sequence | Lists the missing frames (ADR 0028) and the run directories searched |
| A movie exists already | Refuses, as `render` does, unless `--overwrite` |

A product without a frame token, the image of a one-frame run, is left out
with a warning. One frame is not a movie. A cancelled run leaves its
complete frames (ADR 0026). They make no movie, since the run lacks frames.

## Render farm tasks share a root

A render farm gives each machine frames of its own. One machine runs
`umbra render shot010.usda --settings=/Render/final --frames=1..24`.
Another runs it with `--frames=25..48`. Both use `--root` on a shared disk.

With the run directory `<root>/<scene>/<settings>/`, both landed in one
directory. The second refused to start, or with `--overwrite` deleted the
first's frames. The two would have shared one checkpoint and one
`stats.jsonl`.

With the frames in the path, each task has a run directory, a checkpoint
and a report of its own. Each task resumes on its own. `umbra encode` joins
their frames into one movie. A cluster never had the problem: only its
coordinator writes, once per run.

Considered for it:

- **The range only when `--frames` is given**, a whole-animation run
  keeping `<root>/<scene>/<settings>/`. That makes two layouts. A run of
  the stage's range would then share a directory with a farm task's of the
  same frames under another name.
- **A timestamp or random suffix.** `--resume` and `umbra encode` find a
  run directory by its name. So the name must follow from the command line.
- **One `stats.jsonl` per run directory, kept.** The ranges already keep
  farm tasks apart. But a file per frame has three gains:
  - it is how production renderers write per-frame statistics;
  - it sits beside the frame it measures;
  - it lets a resumed run replace a frame's figures, instead of appending a
    second line for the frame it was suspended in.
- **`umbra encode` taking one range directory**, or the union of frames
  with the newest winning. A movie of one task's frames is rarely wanted.
  A silent winner hides a stale run.

## Considered options

- **A fixed layout of umbra's**, such as
  `<run>/frames/<product>/<product>.####.exr`, ignoring the directories of
  `productName`. It is uniform. But umbra would override where the scene
  says its products go, which is what a pipeline sets in `UsdRender`.
- **No run directory**, only aligning the defaults: the checkpoint beside
  the first image and the movie beside the frames. It leaves runs mixed in
  one directory.
- **The run directory chosen by name** (`--output=<dir>` naming the run
  directory itself) rather than a root. A user would pick a name for every
  run. `--resume` and `umbra encode` would need it again.
- **A new directory per run**, named by its date and time. It never
  overwrites anything. But `--resume` cannot tell which directory to
  resume, and directories pile up.
- **Reuse a directory and overwrite only the files the run writes.** A run
  of frames 1 to 120 after one of 1 to 240 leaves the old 121 to 240 beside
  the new frames. A movie then encodes the two runs as one.
- **A manifest of the files each run wrote** (`run.json`). `--overwrite`
  would delete only those files. `umbra encode` would know which frames a
  run was meant to have. It is one more file and format to keep true at
  every write. A directory that belongs to umbra makes it unnecessary for
  overwriting.
- **Paths in options** (`--stats=<file>`, `--checkpoint=<file>`, `-o`).
  They scatter a run's files again. ADR 0026 has the case of a checkpoint
  on a local disk while the images go to a network mount. A root on the
  local disk serves that case instead.
- **`umbra encode` from the files alone**, scanning the run directory for
  sequences of umbra's frames without opening the stage. It cannot tell a
  product renamed in the scene from one that was never rendered. It names
  each movie after file names rather than after the products.

## Consequences

- A run's files are in one directory. A user can list, copy, archive or
  delete it as a whole. Two runs never mix, even two farm tasks under one
  root.
- A run renamed by its frames leaves the directory of an earlier run of
  other frames in place. Rendering 1 to 120 after 1 to 240 writes into `1-120/`
  beside `1-240/`. `umbra encode` then refuses the frames the two share
  until one is deleted.
- The run directory is umbra's. `--overwrite` deletes what a user put in
  it.
- Without a manifest, umbra does not know which frames a run was meant to
  render. A run cancelled at frame 100 of 240 encodes into a movie of 100
  frames without a warning. So does a run rendered with `--no-checkpoint`
  that `umbra encode` reads while it still renders.
- A checkpoint and its images share a disk. Keeping the checkpoint on a
  local disk while the images go to a network mount is no longer possible.
- `umbra encode` opens the stage's layers, without their payloads. So the
  scene must still be readable when the movie is encoded.
- The README's sections on rendering, frames, statistics, checkpoints and
  movies change when this is built, not before. So does
  `docs/architecture.md`.
