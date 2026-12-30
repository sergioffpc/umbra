# directory

The `directory` module owns the run directory, the one directory that a run
writes its files into
(`docs/adr/0030-a-run-writes-into-its-own-directory.md`). A run is one `umbra
render` over its frames. The path of its directory follows from what it
renders, so the same command always finds the same directory:

```text
output/shot010/final/1-24/
<root>/<scene>/<settings>/<frames>/
```

What the directory holds decides what the run does
(`docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md`):

| The run directory | The run |
| --- | --- |
| does not exist, or is empty | renders from its first frame |
| holds a checkpoint, the file from which an unfinished frame goes on | resumes |
| holds anything, and no checkpoint | is refused, with an error that says to remove the directory |

The module deletes nothing. It cannot tell the frames of an earlier run from a
user's files, so the user decides.

The module also owns the frames of a run, the time codes that `--frames` and
`--step` give, since they name the run directory. And it finds the frames of a
product in the run directories, for `umbra encode` and `umbra denoise`.

`include/umbra/coordinator/directory/run_directory.h` explains all of it: the
parts of the path, the files, what the absence of a checkpoint does not tell,
and how a completed run is told from another.

The module names the checkpoint of each frame, `checkpoint.<frame>`. The module
`checkpoint` owns what is in it
(`include/umbra/coordinator/checkpoint/checkpoint_file.h`). This module depends
on `core` and `quantity`, and on `product` for the render products it checks.
It does not depend on `checkpoint`. `apps/umbra` calls it from `umbra render`,
`umbra encode` and `umbra stats`, and the module `denoise` from `umbra
denoise`.

Public headers (`include/umbra/coordinator/directory/`):

- `run_directory.h` owns the run directory.
  - `RunDirectory` gives the run directory's path, with the suffix of a crop
    (`1-24.crop-256x256+812+440`) when the run has one. `SettingsDirectory` gives
    its parent, which holds every run of one scene and settings, and their
    movies.
  - `FramesName` names the frames (`1-24`, `1-24x2`), and `ParseFramesName`
    reads them back.
  - `CheckProductFiles` refuses a run when the file of a product would lie
    outside the run directory.
  - `CheckFrameTokens` refuses a run when two of its frames give a product the
    same file name. The later frame would replace the earlier.
  - `ClassifyRunDirectory` decides whether the run starts, resumes or is
    refused. It runs before anything slow.
  - `CreateRunDirectory` creates the run directory.
  - `CheckpointFileName` names the checkpoint of a frame, and `CheckpointsIn`
    finds those of a run directory.
  - `RunsIn` lists every run directory of a settings' directory, each with
    the checkpoints that it holds. `umbra stats` joins them all.
  - `RunsOfFrames` lists the runs whose frames `umbra encode` joins.
    `FindProductFrames` then looks for every frame that each directory's name
    gives.
  - `RemoveToRenderAgain`, `RenderFirst` and `HeldTwiceList` give the words
    that the errors of the commands share.
- `frames.h` owns the frames of a run: the time codes that a range and a step
  give.
  - `ParseFrames` and `ParseStep` read `--frames` and `--step`.
  - `Frames` counts the frames of a range, and gives the time code of each.
    `FramesOf` takes the range of `--frames`, else the stage's own, else the
    default time alone.
- `product_frames.h` owns how the frames of a product are found in the run
  directories, for `umbra encode` and `umbra denoise`.
  - `FrameFilesOf` splits a productName into the directory that all its frames
    share, and the pattern of their paths below it.
  - `FindProductFrames` finds the frames in every run. It refuses a product
    without a frame, a frame that two runs hold, and a run that lacks a frame
    that its name gives. It counts the frames that are not finished: those
    whose run holds their checkpoint.
  - `FindFramesToDenoise` finds the frames to denoise, of any product, the run
    of the default time included. It counts the frames that a run lacks, and
    refuses a frame that two runs hold. `SearchedProductOf` gives a product
    with or without a frame token.

The tests are in `tests/coordinator/directory/`.
