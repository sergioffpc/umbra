# checkpoint

The `checkpoint` module holds a run's checkpoint
(`docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md`). It says what the
checkpoint holds, writes its file, and reads the file back to resume the
run. The file is in the run directory, which `directory` owns
(`include/umbra/coordinator/directory/run_directory.h`).

The module does these things:

- It names the states of a run, and takes the requests that suspend or
  cancel the run.
- It writes the checkpoint of the frame in progress as one multipart
  OpenEXR file, and reads it back.
- It deletes nothing in the run directory but the checkpoint of a run that
  ends.
- It refuses a resume whose run changed, and names what changed.

The module writes and reads the file through `bridge::oiio`. It depends on
`core` and `quantity`, on that bridge, and on `film`, `product` and
`provenance`, of `contract`. It holds no OpenUSD and no Hydra. So the
coordinator node of `run`, which links no Hydra, writes and reads the file
(`include/umbra/coordinator/run/coordinator_node.h`). `apps/umbra` hands a run's
signals to the `RunControl` of `checkpoint.h`.

Public headers (`include/umbra/coordinator/checkpoint/`):

- `checkpoint.h`: a run's state, and its checkpoint. It owns the theory of
  both.
  - The states of a run, and `RunControl`, which asks a run to suspend or
    cancel.
  - What a checkpoint holds: each product frame's film, with its pass
    ranges. The coordinator node takes them from its product films.
    `checkpoint_file.h` writes the checkpoint.
- `checkpoint_file.h` owns the file's layout. Each product of the frame in
  progress has one part per render var, and every header holds the run's
  identity. The identity holds the run's `Build`
  (`include/umbra/base/core/build.h`). The file records the build's version,
  and its commit abbreviated.
  - `WriteCheckpoint` writes the file beside the old one, and renames it
    over the old one.
  - `RemoveCheckpoint` removes the file.
  - `CanonicalScenePath` is the part of the identity the program gathers.
    The layers' digests come from the `DigestLayers` of `provenance`
    (`include/umbra/contract/provenance/stage_identity.h`).
- `resume.h` reads a checkpoint back and checks it.
  - `ReadCheckpoint` reads the file.
  - `CheckSameRun` compares the identity with the run's identity now, part
    by part. It compares the two builds' commits abbreviated, as the file
    records them. It also compares the textures' sizes and times on the
    disk.
  - `FirstFrameToRender` finds where the resumed run starts among the
    frames to render.

The tests are in `tests/coordinator/checkpoint/`.
