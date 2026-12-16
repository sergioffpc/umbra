# A device that runs out of passes of a frame starts the next one

Superseded by docs/adr/0036-frames-render-one-after-another.md.

This decision revises
docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md. Under ADR
0021, every device of a render works on the same frame. The next frame's
sync and commit wait until every device has returned from the last one.
This decision lets a device that finds no pass left to take in its frame
move on to the next frame, at most one frame ahead.

It also revises these decisions, whose headers say how:

- docs/adr/0012-umbra-is-a-hydra-renderer.md;
- docs/adr/0013-devices-render-from-their-own-memory.md;
- docs/adr/0022-remote-devices-are-reached-over-tcp.md;
- docs/adr/0024-workers-find-their-coordinator-by-mdns.md;
- docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md.

A frame ends with a tail. When its counter is exhausted, the devices that
hold the last batches still render them, and every other device waits. The
more devices a render has, the larger the share of each frame the tail
takes. A render may have more devices than a product has passes, such as a
large cluster (docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
Some of its devices then never get a pass. Starting the next frame on the
devices that wait keeps them busy.

## Each device moves through the frames on its own

Every device holds render data of its own
(docs/adr/0013-devices-render-from-their-own-memory.md). So it holds one
frame of the scene at a time. A device that moves to frame N+1 applies
N+1's change set to its own render data. Meanwhile the devices still on
frame N render from theirs.

The commit of a frame is no longer one step that every device takes
together. Each device takes it when it moves to that frame, and its host
thread applies it. A worker's commit already happens that way, when it
receives a change set.

## At most two frames are in progress

- The host syncs frame N+1 while frame N renders. So N+1's change set is
  ready when the first device runs out of N's passes. Devices read no host
  memory while they render, so the sync changes nothing they read.
- Each render product of a frame in progress has its own counter of passes.
  Each device has its own film for that product. A device takes passes from
  the oldest product, of the oldest frame, that has passes left to hand
  out. It moves to a later product, or to the next frame, only when none
  has.
- A device moves to frame N+1 only while N is the oldest frame not yet
  merged. Frame N+2 waits until N is merged and written. So at most two
  frames are in progress, which bounds the films and the change sets the
  render holds.
- The merge, the denoise and the write of a product run on the host when
  its last pass is in, while the devices render the next frame.

## Passes returned to a frame every device has left

A worker that leaves or fails returns the passes it took
(docs/adr/0024-workers-find-their-coordinator-by-mdns.md). It may return
passes of frame N after every other device has moved to N+1. No device then
holds N's render data any more. Change sets only move render data forward.

So the coordinator keeps two things until frame N is merged:

- a snapshot of frame N, the change set of the whole stage as of N's
  commit. It already builds such snapshots for workers that join a run in
  progress.
- the change sets of the commits after N's.

A device on N+1 may find passes of N to take, with no device on N. That
device rebuilds its render data from N's snapshot and renders the passes.
It then moves to N+1 again by committing the change sets kept after N once
more. The cost is those change sets in the coordinator's host memory while
two frames are in progress. A rebuild costs more only when a worker leaves
or fails in the tail of a frame.

The passes returned to a product belong to its counter of passes. They live
as long as the counter, until every device has left the product, and are
gone with it. The device that stands for the workers keeps nothing of a
product once it is finished. A device that looks for returned passes looks
only at the products it left that are not finished.

## What else changes

- **Statistics.** The phases of
  docs/adr/0023-phases-are-timed-and-reported.md of two frames overlap in
  time. Each frame's line of the report still holds that frame's phases.
  The frame's time runs from its sync to its last write.
- **Checkpoints.** A checkpoint of
  docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md holds up to two frames
  in progress.
- **Determinism.** Pass `s` of a product is the same computation on every
  device. So which frame a device is on changes when a pass renders, not
  what it computes.

## Considered options

- **Every device on the same frame**, as before. Rejected. It pays the tail
  of every frame on every device.
- **Parallel frames by clusters only**: several clusters, each a range of
  frames. It stays possible. But it does not remove the tail inside each
  cluster.
- **No limit on how far ahead a device runs.** Rejected. Films and change
  sets of frames in progress would pile up behind a slow frame. There would
  be no gain, since the oldest frame still waits for its last pass.
- **A device moves ahead only while one of the coordinator's devices stays
  behind.** Rejected. It fails with `--devices=none` on the coordinator. It
  holds back devices for a failure that rarely comes.
- **Devices move ahead only once no worker holds passes of the frame.**
  Rejected. It removes the tail only for the coordinator's devices, not in
  a cluster, where the tail costs the most.
