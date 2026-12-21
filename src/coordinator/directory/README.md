# directory

The `directory` module owns the run directory, the one directory a run
writes into (`docs/adr/0030-a-run-writes-into-its-own-directory.md`). The
run directory's contents decide whether a run starts, resumes or is refused
(`docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md`).

The module does these things:

- It finds the run directory, and classifies it as empty, resumable or
  refused.
- It tells a run that has not completed by its checkpoint.
- It deletes nothing in the run directory.

The module names the checkpoint's file, and `checkpoint` owns its layout
(`include/umbra/coordinator/checkpoint/checkpoint_file.h`). The module
depends on `core` and `quantity`, and on `product` for the render products
it checks. It does not depend on `checkpoint`. `apps/umbra` calls it from
`umbra render`, `umbra encode` and `umbra stats`.

Public headers (`include/umbra/coordinator/directory/`):

- `run_directory.h` owns the run directory.
  - `RunDirectory`: the path `<root>/<scene>/<settings>/<frames>/`, under
    `SettingsDirectory`.
  - `FramesName` names the frames (`1-24`, `1-24x2`), and `ParseFramesName`
    reads them back.
  - `ClassifyRunDirectory` runs before anything slow. A run directory that
    is missing or empty renders from the start. One that holds a checkpoint
    resumes. Any other is refused, and the error says to remove it in the
    words of `RemoveToRenderAgain`.
  - `RunsIn`: every run directory of a settings' directory, the default
    time's included, each with whether its run has completed. `umbra stats`
    joins them all.
  - `CompletedRuns`: the completed run directories of frames, whose frames
    `umbra encode` joins.
  - `RenderFirst` and `HeldTwiceList`: the words that `umbra encode` and
    `umbra stats` share, for a settings' directory with no run and for
    frames that two run directories hold.
  - `RemoveToEncodeAgain`: the same words, for a movie `umbra encode` does
    not replace.
  - `CreateRunDirectory` creates the run directory.
  - `CheckFrameTokens` refuses a run of several frames whose products would
    write each frame over the last.

The tests are in `tests/coordinator/directory/`.
