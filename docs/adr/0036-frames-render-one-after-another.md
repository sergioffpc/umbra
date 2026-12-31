# Frames render one after another, and a render node syncs one ahead

Revised by docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md:
the film interval that bounds a frame's tail is each render node's own T.
The coordinator chooses it, from 1 s to 60 s.

Revised by docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md:
a GPU device that fails as it renders sits out the rest of the run. It
does as a device that runs out of memory at its commit does. The passes
lost with its film go back to the coordinator.

Revised by docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md:
with `--to-pass`, a frame stops before its last pass, and the next one starts.
Several frames of a run may then have a checkpoint.

This decision revises docs/adr/0013-devices-render-from-their-own-memory.md.
Under ADR 0013, a commit that fails on any device stops the render. Under
this decision, a device the frame does not fit sits out the rest of the run
instead.
The hold that ADR 0013 names `delegate::FrameCommit::kWhenAsked` is
`delegate::Session::StartFrame`. That function holds the frame it syncs
from the devices until `delegate::Session::CommitFrame` hands it to them
(`include/umbra/render/frontend/session/session.h`).

This decision supersedes docs/adr/0027-devices-run-one-frame-ahead.md.
Under ADR 0027, a device that ran out of passes of frame N committed and
started N+1 while other devices still rendered N. A device came back to N
for passes returned to it, with its render data rebuilt from a snapshot.

This decision follows from docs/adr/0035-only-the-render-node-renders.md:
the coordinator hands out the passes and folds the films, and only the
render nodes sync and commit. It also revises
docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md, as that decision's
opening says: its checkpoint holds one frame.

## Frame N+1 starts once N is folded

The coordinator announces frame N+1 (`kFrame`) once it has folded the last
partial film of N. This holds on a cluster and locally alike. No device has
a frame N+1 while another device still renders N. So:

- **No device ever holds two frames**, and a render node never goes back to
  a frame. Once N+1 is announced, N has no pass left to hand out. The
  snapshot, the rebuild and the way back of ADR 0027 have nothing left to
  serve.
- **The coordinator bounds the tail of a frame.** The next frame does not
  hide it. Blocks sized by each render node's rate keep the tail to about
  the film interval.
- The coordinator holds two product films per product, its double buffer,
  whatever the number of frames a render has. Frames in flight do not pile
  them up.

## A render node syncs one frame ahead

A render node's host syncs N+1 while its devices render N. The sync is
Hydra, dicing, host copies and the change set. Devices read no host memory
while they render, so the sync changes nothing they read. The host holds
N+1 from the devices (`delegate::FrameCommit::kWhenAsked`). It commits N+1
on every device, each on its own thread, only when the coordinator
announces N+1. The sync is the slowest step between two frames. So the
render of the frame before hides it. On a device, only the commit lies
between two frames. The commit is a copy into each device's memory.

`kFrame` names the frame's products by their prim paths, in the
RenderSettings' order. The render node checks them against its own sync of
the same settings at the same time code. On a mismatch, it leaves
(`kBye`) and names both lists. Otherwise the two sides would fold a
product's passes into another's film.

## A device the frame does not fit sits out the rest of the run

Take a device whose memory the frame's render data does not fit. The
device says so at its commit (`kResourceExhausted`) and sits out the frame
and the rest of the run. It renders none of their passes, and the other
devices render them. It is no error. `kCommitted` reports, per device,
whether the frame fit and the memory the device holds. A render node asks
for passes only for the devices that fit.

The device sits out the rest of the run, not the frame alone, because it is
given no change set again. Its commit stopped halfway, so it holds a part of
the frame at most. The next change set gives only what changed since. To
render again, the device would need every prim whole. The host does not hold
them (docs/adr/0013-devices-render-from-their-own-memory.md frees the host
copies once every device has committed). A device that ran out of memory
may drop what it holds then. When no device of any render node fits a
frame, the coordinator fails the run and names the frame.

## The write overlaps the next frame

A thread of its own denoises and writes N. Meanwhile, one product film of
each product holds N's final film. The coordinator grants no partial film
of N+1 of that product (`kFilmSend`) until the write ends. Then both
product films become N+1's double buffer. The wait is rare: a render node
sends its first partial film of N+1 only once it has rendered some of it.

## Considered options

- **Keep devices one frame ahead (ADR 0027).** Rejected. The coordinator
  hands out the passes. A lost render node may return N's passes while a
  device is ahead on N+1. That device needs the snapshot and the rebuild
  again. The coordinator needs two frames' films per product.
- **Sync N+1 only once N+1 is announced.** Rejected. The sync reads the
  stage and dices. It would sit between every two frames on every device.
- **Commit N+1 as soon as it is synced, before its announcement.**
  Rejected. A device would hold two frames: the one it renders and the one
  it commits. That doubles its memory for the scene.
