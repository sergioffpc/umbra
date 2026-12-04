# resume

What decides whether a run continues or starts over, and which files are
deleted: the run directory a run writes into
(`docs/adr/0030-a-run-writes-into-its-own-directory.md`) and the checkpoint
file in it (`docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md`). It finds
the run directory, refuses one that holds files unless `--overwrite` empties
it, and tells a run that has not completed by its checkpoint; it writes the
checkpoint of the frames in progress as one multipart OpenEXR file, reads it
back, and refuses a resume whose run changed, naming what changed. What a
checkpoint holds is the render module's
(`include/umbra/render/checkpoint.h`); this module owns the file. It
writes and reads the file through `ext::oiio`, and depends on `core`,
`device`, `render` and that bridge, not on the render delegate, so that the
coordinator of a distributed render, which links no Hydra, writes and reads
it too (`include/umbra/coordinator/coordinator.h`). The `umbra` program
calls it from `umbra render` and `umbra encode`, and keeps the thread that
writes a local run's checkpoint every interval while it renders
(`apps/umbra/checkpoint_thread.h`).

Public headers (`include/umbra/resume/`):

- `run_directory.h`: `RunDirectory`, `<root>/<scene>/<settings>/<frames>/`,
  its frames named by `FramesName` and read back by `ParseFramesName`
  (`1-24`, `1-24x2`), under `SettingsDirectory`; the checks before
  anything slow, that a new run can start there (`CheckRunDirectory`),
  that `--resume` finds a checkpoint there (`CheckResumable`), and the
  completed run directories of frames whose frames `umbra encode` joins
  (`CompletedRuns`); `PrepareRunDirectory`, which creates it or, for
  `--overwrite`, deletes every entry in it and nothing outside it; and
  `CheckFrameTokens`, which refuses a run of several frames whose products
  would write each frame over the last.
- `checkpoint_file.h`: the file's layout, one part per render var of each
  product of each frame in progress, with the run's identity in every
  header; `WriteCheckpoint`, beside the old file and renamed over it;
  `RemoveCheckpoint`; and the parts of the identity the program gathers,
  `CanonicalScenePath`; the layers' digests are the render module's
  `DigestLayers` (`include/umbra/render/stage_identity.h`).
- `resume.h`: `ReadCheckpoint`; `CheckSameRun`, which compares the
  identity with the run's now, part by part, and the textures' sizes and
  times on the disk; and `FirstFrameToRender`, where the resumed run starts
  among the frames to render.

Its tests are in `tests/resume/`.
