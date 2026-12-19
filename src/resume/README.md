# resume

The resume module decides whether a run starts, resumes or is refused. Two
things decide it:

- the run directory the run writes into
  (`docs/adr/0030-a-run-writes-into-its-own-directory.md`);
- the checkpoint file in that directory
  (`docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md`).

The run directory's contents decide what the run does
(`docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md`).

The module does these things:

- It finds the run directory, and classifies it as empty, resumable or
  refused.
- It tells a run that has not completed by its checkpoint.
- It deletes nothing in the run directory but the checkpoint of a run that
  ends.
- It writes the checkpoint of the frame in progress as one multipart
  OpenEXR file, and reads it back.
- It refuses a resume whose run changed, and names what changed.

The render module owns what a checkpoint holds
(`include/umbra/coordinator/checkpoint/checkpoint.h`). This module owns the file. It writes
and reads the file through `ext::oiio`. It depends on `core`, `device`,
`render` and that bridge, and not on the render delegate. So the
coordinator node of a distributed render, which links no Hydra, writes and
reads the file too (`include/umbra/coordinator/run/coordinator_node.h`). The
`umbra` program calls the module from `umbra render` and `umbra encode`.

Public headers (`include/umbra/resume/`):

- `run_directory.h` owns the run directory.
  - `RunDirectory`: the path `<root>/<scene>/<settings>/<frames>/`, under
    `SettingsDirectory`.
  - `FramesName` names the frames (`1-24`, `1-24x2`), and `ParseFramesName`
    reads them back.
  - `ClassifyRunDirectory` runs before anything slow. A run directory that
    is missing or empty renders from the start. One that holds a checkpoint
    resumes. Any other is refused, and the error says to remove it in the
    words of `RemoveToRenderAgain`.
  - `CompletedRuns`: the completed run directories of frames, whose frames
    `umbra encode` joins.
  - `RemoveToEncodeAgain`: the same words, for a movie `umbra encode` does
    not replace.
  - `CreateRunDirectory` creates the run directory.
  - `CheckFrameTokens` refuses a run of several frames whose products would
    write each frame over the last.
- `checkpoint_file.h` owns the file's layout. Each product of the frame in
  progress has one part per render var, and every header holds the run's
  identity.
  - `WriteCheckpoint` writes the file beside the old one, and renames it
    over the old one.
  - `RemoveCheckpoint` removes the file.
  - `CanonicalScenePath` is the part of the identity the program gathers.
    The layers' digests come from the render module's `DigestLayers`
    (`include/umbra/contract/provenance/stage_identity.h`).
- `resume.h` reads a checkpoint back and checks it.
  - `ReadCheckpoint` reads the file.
  - `CheckSameRun` compares the identity with the run's identity now, part
    by part. It also compares the textures' sizes and times on the disk.
  - `FirstFrameToRender` finds where the resumed run starts among the
    frames to render.

The tests are in `tests/resume/`.
