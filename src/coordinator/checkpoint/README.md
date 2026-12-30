# checkpoint

A run's checkpoints: the files from which a stopped render goes on, one for
each unfinished frame
([ADR 0026](../../../docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md)). A
render may take hours, and its process may end before that. So the coordinator
node, the process that directs the render, saves the frame in progress to a file
every 15 minutes, as the run suspends, and when `--to-pass` stops the frame.
This module says what the checkpoint holds, writes the file, and reads it back.
The module `run` decides when to write it (`src/coordinator/run/checkpoints.h`).

## From a stop to a resumed run

1. A signal asks the run to suspend. `apps/umbra` hands it to `RunControl`, and
   the coordinator node reads the request there.
2. The coordinator node gives the module the frame in progress: the film of each
   product, with the passes that it holds in each zone of its image
   (`include/umbra/contract/film/zone_passes.h`).
3. The module writes the frame, with the run's identity, to the file
   `checkpoint.<frame>` in the run directory. It replaces the last checkpoint of
   that frame only once the new one is whole on the disk.
4. The user runs the same command again. The module reads the header of each
   checkpoint, and compares the run's identity with the one it has now. It
   refuses to resume when they differ, and names what changed.
5. The module finds the frame of each checkpoint among those to render. When its
   turn comes, the coordinator node reads the whole checkpoint, and renders the
   passes that it lacks.

A run that crashes skips steps 1 to 3. It goes on from the last checkpoint
written while it rendered.

The identity covers umbra's build, the scene, its render settings, its layers
and the color configuration. It does not cover the textures, nor the files
that the color configuration names. A change to one of them between the two runs
goes unnoticed (`resume.h`).

## The module

The module writes and reads the file through the OpenImageIO bridge,
`bridge::oiio`. It also depends on `core` and `quantity`, of `base`, and on
`film`, `product` and `stage_identity`, of `contract`. It links neither OpenUSD
nor Hydra, so the coordinator node, which links no Hydra, can use it.

In the run directory, which `directory` owns, the module deletes only the
checkpoint that it is told to, and its temporary file.

Public headers (`include/umbra/coordinator/checkpoint/`):

- `checkpoint.h` owns what a run is, its states, and what a checkpoint holds.
  - `RunControl` carries the request to suspend or cancel, from a signal handler
    to the coordinator node.
  - `CheckpointFrame` is an unfinished frame, with a `CheckpointProduct` per
    product and a `CheckpointVar` per render var.
- `checkpoint_file.h` owns the file's layout, and what a crash leaves on the
  disk.
  - `WriteCheckpoint` writes the file, and `RemoveCheckpoint` removes it.
  - `CheckpointIdentity` is what the file says of its run, its kind of device
    included (`include/umbra/contract/metric/device_kind.h`). The digests of the
    layers and of the color configuration come from `stage_identity`
    (`include/umbra/contract/stage_identity/stage_identity.h`).
  - `CanonicalScenePath` gives every spelling of a scene's path the same path.
- `resume.h` owns how a run goes on.
  - `ReadCheckpoint` reads the file, and `ReadCheckpointHeader` all of it but
    the pixels.
  - `ReadCheckpointKind` reads the kind of device alone, from the header.
    `umbra render --dry-run` calls it.
  - `CheckSameRun` compares the run's identity in the file with the one now.
  - `FrameOfCheckpoint` finds the frame of a checkpoint among those to render.

The tests are in `tests/coordinator/checkpoint/`.
