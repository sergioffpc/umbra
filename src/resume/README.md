# resume

What decides whether a run starts, resumes or is refused: the run
directory a run writes into
(`docs/adr/0030-a-run-writes-into-its-own-directory.md`) and the checkpoint
file in it (`docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md`), whose
contents decide what the run does
(`docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md`). It
finds the run directory, classifies it as empty, resumable or refused, and
tells a run that has not completed by its checkpoint; it deletes nothing
in it but the checkpoint of a run that ends. It writes the
checkpoint of the frames in progress as one multipart OpenEXR file, reads it
back, and refuses a resume whose run changed, naming what changed. What a
checkpoint holds is the render module's
(`include/umbra/render/checkpoint.h`); this module owns the file. It
writes and reads the file through `ext::oiio`, and depends on `core`,
`device`, `render` and that bridge, not on the render delegate, so that the
coordinator of a distributed render, which links no Hydra, writes and reads
it too (`include/umbra/coordinator/coordinator.h`). The `umbra` program
calls it from `umbra render` and `umbra encode`.

Public headers (`include/umbra/resume/`):

- `run_directory.h`: `RunDirectory`, `<root>/<scene>/<settings>/<frames>/`,
  its frames named by `FramesName` and read back by `ParseFramesName`
  (`1-24`, `1-24x2`), under `SettingsDirectory`; the checks before
  anything slow: `ClassifyRunDirectory`, which finds a run directory
  missing or empty, to render from the start, or holding a checkpoint, to
  resume, and refuses any other, saying to remove it in the words of
  `RemoveToRenderAgain`, and the completed run directories of frames whose
  frames `umbra encode` joins (`CompletedRuns`); `RemoveToEncodeAgain`,
  the same words for a movie `umbra encode` will not replace;
  `CreateRunDirectory`;
  and `CheckFrameTokens`, which refuses a run of several frames whose
  products would write each frame over the last.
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
