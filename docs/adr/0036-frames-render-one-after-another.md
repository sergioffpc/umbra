# Frames render one after another, and a render node syncs one ahead

Revised by docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md:
the partial-film interval that bounds a frame's tail is each render node's
own T, which the coordinator chooses, from 1 s to 60 s.

Revised by docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md:
a GPU device that fails as it renders sits out the rest of the run, as one
that runs out of memory at its commit does, and the passes lost with its
film go back to the coordinator.

This decision revises docs/adr/0013-devices-render-from-their-own-memory.md,
under which a commit that fails on any device stops the render: a device
the frame does not fit sits it out instead. The hold it names
`delegate::FrameCommit::kWhenAsked` is `delegate::Session::StartFrame`,
which holds the frame it syncs from the devices until
`delegate::Session::CommitFrame` hands it to them
(`include/umbra/delegate/session.h`).

This decision supersedes docs/adr/0027-devices-run-one-frame-ahead.md, under
which a device that ran out of passes of frame N committed and started N+1
while other devices still rendered N, and a device came back to N, its render
data rebuilt from a snapshot, for passes returned to it. It follows from
docs/adr/0035-only-the-render-node-renders.md: the coordinator hands out the
passes and folds the films, and only the render nodes sync and commit. It
also revises docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md, as that
decision's opening says: its checkpoint holds one frame.

## Frame N+1 starts once N is folded

The coordinator announces frame N+1 (`kFrame`) once the last partial film of
N has been folded, on a cluster and locally alike. There is no frame N+1 on a
device while another device still renders N, so:

- **No device ever holds two frames**, and a render node never goes back to
  a frame: once N+1 is announced, N has no pass left to hand out. The
  snapshot, the rebuild and the way back of ADR 0027 have nothing left to
  serve.
- **The tail of a frame is bounded by the coordinator**, not hidden by the
  next frame: blocks sized by each render node's rate keep it to about the
  partial-film interval.
- The films a coordinator holds per product are two, its double buffer,
  whatever the number of frames a render has; frames in flight do not pile
  them up.

## A render node syncs one frame ahead

A render node's host syncs N+1 (Hydra, dicing, host copies, the change set)
while its devices render N; devices read no host memory while they render, so
the sync changes nothing they read. It holds N+1 from the devices
(`delegate::FrameCommit::kWhenAsked`) and commits it on every device, each on
its own thread, only when the coordinator announces N+1. The sync, the
slowest step between two frames, is thus hidden behind the render of the
frame before; only the commit, a copy into each device's memory, lies between
two frames on a device.

`kFrame` names the frame's products by their prim paths, in the
RenderSettings' order. The render node checks them against its own sync of
the same settings at the same time code and leaves (`kLeave`), naming both
lists, on a mismatch: the two sides would otherwise fold a product's passes
into another's film.

## A device the frame does not fit sits it out

A device whose memory the frame's render data does not fit says so at its
commit (`kResourceExhausted`) and sits the frame out: it renders none of the
frame's passes, which the other devices render, and it is no error.
`kCommitted` reports, per device, whether the frame fit and the memory it
holds, and a render node asks for passes only for the devices that fit.

Revised by #657: the device sits out the rest of the run, not the frame
alone, and is given no change set again. Its commit stopped halfway, so it
holds a part of the frame at most, and the next change set gives only what
changed since; to render again it would need every prim whole, which the
host no longer holds (docs/adr/0013-devices-render-from-their-own-memory.md
frees the host copies once every device has committed). A device that ran
out of memory may drop what it holds then. When no device of any render
node fits a frame, the coordinator fails the run, naming the frame.

## The write overlaps the next frame

While N is denoised and written, on a thread of its own, one film of each
product holds N's final film. No partial film of N+1 of that product is let
go (`kFilmSend`) until the write ends; then both films become N+1's double
buffer. The wait is rare: a render node sends its first film of N+1 only once
it has rendered some of it.

## Considered options

- **Keep devices one frame ahead (ADR 0027).** Rejected: with the passes
  handed out by the coordinator, a device ahead on N+1 while N's passes are
  returned by a lost render node needs the snapshot and the rebuild again,
  and two frames' films on the coordinator per product.
- **Sync N+1 only once N+1 is announced.** Rejected: the sync, which reads
  the stage and dices, would sit between every two frames on every device.
- **Commit N+1 as soon as it is synced, before its announcement.** Rejected:
  a device would hold two frames, the one it renders and the one it commits,
  doubling its memory for the scene.
