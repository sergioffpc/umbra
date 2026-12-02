# A run writes into its own directory

This decision revises:
- docs/adr/0012-umbra-is-a-hydra-renderer.md, on where a render product's
  relative name is resolved;
- docs/adr/0023-phases-are-timed-and-reported.md, on where `--stats`
  writes;
- docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md, on the name and the
  place of the checkpoint and on its options;
- docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md, on how
  `umbra encode` finds its frames and where it writes the movie.

A run of an animation writes one OpenEXR file per frame and render product:
a few hundred frames of three products make a thousand files. A run also
writes a checkpoint (ADR 0026) and a report (ADR 0023), and a movie is
encoded from its frames (ADR 0028). Each of these used to land in a place of
its own: the products where their names said, relative to the directory
umbra ran in; the checkpoint beside the first image; the report and the
movie wherever their options pointed. Two runs of a scene wrote over each
other's frames without a word, and a movie could be encoded from the frames
of two runs mixed.

## Every run has a directory, and every name in it is inferred

The run directory is `<root>/<scene>/<settings>/`:

- `<root>` is `renders/`, relative to the directory umbra runs in, or the
  directory `--root=<dir>` names. It is the one directory a user chooses.
- `<scene>` is the name of the scene's file without its extension:
  `shot010` for `shot010.usda`.
- `<settings>` is the name of the render settings prim the run uses:
  `final` for `/Render/final`. A stage without render settings, rendered
  with its implicit product, uses `default`.

The settings are part of a run's identity, because they choose its products,
resolution and samples. So a preview and a final render of one scene sit
side by side, and the directory never depends on which settings the stage
names as its default.

No option of umbra takes the path of a file. Every file a run writes has a
name umbra infers, in a place that follows from the root, the scene and the
settings:

| File | Where |
|---|---|
| Each render product | Its `productName`, relative to the run directory |
| The checkpoint (ADR 0026) | `checkpoint` |
| The report of `--stats` (ADR 0023) | `stats.jsonl` |
| The movie of each product (ADR 0028) | `<product>.mp4` |

The scene still names its products. A product's `productName` chooses the
subdirectories and the file name inside the run directory, as a pipeline
sets it in `UsdRender`. A `productName` that is an absolute path is written
where it says, outside the run directory.

The checkpoint's content stays a multipart OpenEXR file, as ADR 0026
decides. Its name has no `.exr` suffix, so a glob of the run's images
(`*.exr`) never takes it for a frame. Tools that read OpenEXR recognise it by
its contents: `tev checkpoint` opens it.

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
holds any file, umbra refuses to start, with an error that names the
directory and the two ways on:

- `--resume`, which continues the suspended run whose checkpoint is there
  (ADR 0026);
- `--overwrite`, which empties the directory, then starts.

umbra keeps no list of the files a run wrote. Any file in the directory
means a run was there, and `--overwrite` deletes every file in it,
including files a user put there. The README says so: the run directory is
umbra's. The module `resume` (`src/resume/`) finds it, refuses it or empties
it, and tells a run that has not completed by its checkpoint.

A run of several frames whose product has a `productName` without a frame
token (`$F`, `$F4`, `$FF`) is a usage error before anything renders.
Otherwise every frame would overwrite the last, and hours of rendering would
leave one image. A run of one frame may still name its product without one.

## `umbra encode` reads the render settings

```
umbra encode shot010.usda [--settings=<prim>] [--root=<dir>] [--overwrite]
```

`umbra encode` opens the stage without loading its payloads, only to read
the render settings, and finds the run directory as `umbra render` does.
For each product whose `productName` has a frame token, it finds the frames
in the run directory and encodes them into `<product>.mp4` beside them.
`<product>` is the product's file name without its frame token and its
extension: `beauty.$F4.exr` makes `beauty.mp4`. The frame rate still comes
from the frames' `framesPerSecond` (ADR 0028), since the frames on disk say
at what rate they were rendered, whatever the stage says now.

Before encoding anything, it fails with a usage error when:

| Case | Error |
|---|---|
| The run directory does not exist | Names the directory expected and the root |
| The run directory holds a `checkpoint` | The run has not completed: it is suspended, failed, or still rendering. Suggests `umbra render --resume` |
| A product with a frame token has no file | Names the product and the name searched for, as after a rename in the scene |
| Frames are missing within a sequence | Lists the missing frames (ADR 0028) |
| A movie exists already | Refuses, as `render` does, unless `--overwrite` |

A product without a frame token, the image of a one-frame run, is left out
with a warning: one frame is not a movie. A cancelled run leaves its
complete frames (ADR 0026), and they make a movie when they are contiguous.

## Considered options

- **A fixed layout of umbra's**, such as
  `<run>/frames/<product>/<product>.####.exr`, ignoring the directories of
  `productName`. It is uniform, but umbra would override where the scene
  says its products go, which is what a pipeline sets in `UsdRender`.
- **No run directory**, only aligning the defaults: the checkpoint beside
  the first image and the movie beside the frames. It leaves runs mixed in
  one directory.
- **The run directory chosen by name** (`--output=<dir>` naming the run
  directory itself) rather than a root. A user would pick a name for every
  run, and `--resume` and `umbra encode` would need it again.
- **A new directory per run**, named by its date and time. It never
  overwrites anything, but `--resume` cannot tell which directory to
  resume, and directories pile up.
- **Reuse a directory and overwrite only the files the run writes.** A run
  of frames 1 to 120 after one of 1 to 240 leaves the old 121 to 240 beside
  the new frames, and a movie encodes the two runs as one.
- **A manifest of the files each run wrote** (`run.json`), so that
  `--overwrite` deletes only those, and so that `umbra encode` knows which
  frames a run was meant to have. It is one more file and format to keep
  true at every write. A directory that belongs to umbra makes it
  unnecessary for overwriting.
- **Paths in options** (`--stats=<file>`, `--checkpoint=<file>`, `-o`).
  They scatter a run's files again. ADR 0026's case of a checkpoint on a
  local disk while the images go to a network mount is served by a root on
  the local disk instead.
- **`umbra encode` from the files alone**, scanning the run directory for
  sequences of umbra's frames without opening the stage. It cannot tell a
  product renamed in the scene from one that was never rendered, and names
  each movie after file names rather than after the products.

## Consequences

- A run's files are in one directory, which can be listed, copied, archived
  or deleted as a whole, and two runs never mix.
- The run directory is umbra's. `--overwrite` deletes what a user put in
  it.
- Without a manifest, umbra does not know which frames a run was meant to
  render. A run cancelled at frame 100 of 240 encodes into a movie of 100
  frames without a warning, and so does a run rendered with
  `--no-checkpoint` that `umbra encode` reads while it still renders.
- A checkpoint and its images share a disk. Keeping the checkpoint on a
  local disk while the images go to a network mount is no longer possible.
- `umbra encode` opens the stage's layers, without their payloads, so the
  scene must still be readable when the movie is encoded.
- The README's sections on rendering, frames, statistics, checkpoints and
  movies, and `docs/architecture.md`, change when this is built, not
  before.
