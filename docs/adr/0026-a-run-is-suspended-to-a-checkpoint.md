# A run is suspended to a checkpoint, resumed from it, or cancelled

This decision is revised by
docs/adr/0030-a-run-writes-into-its-own-directory.md, under which the
checkpoint is the file `checkpoint` in the run's directory,
`--checkpoint=<file>` and `--resume=<file>` are gone, and
`--checkpoint=none` is `--no-checkpoint`. It is revised by
docs/adr/0027-devices-run-one-frame-ahead.md, under which a checkpoint
holds up to two frames in progress. ADR 0027 is superseded by
docs/adr/0036-frames-render-one-after-another.md, under which a checkpoint
holds one frame.
It is revised by the distributed render of
docs/adr/0035-only-the-render-node-renders.md and
docs/adr/0036-frames-render-one-after-another.md, as **The checkpoint of a
distributed render** below says: the coordinator writes the checkpoint from
its own films, asks no render node for a copy, and holds one frame in it;
a suspend stops every render node and waits for their films; and a run
without a cluster that loses its last render node writes the checkpoint
before it fails.
It is revised by
docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md, under
which every run writes its checkpoint every 15 minutes, a fixed interval,
`--no-checkpoint` and `--checkpoint-interval` are gone, and a run resumes
whenever its run directory holds a checkpoint, without `--resume`; a
checkpoint of a run that changed is refused and kept, and the error says to
remove the run directory; and under which SIGINT cancels only once a
second SIGINT within 5 seconds confirms it, a suspend says that the same
command resumes the run, and a second signal no longer ends umbra at once:
once a run suspends or cancels, SIGINT, SIGTERM and SIGTSTP change nothing,
and only SIGQUIT ends it at once.
It is revised by
docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md, under
which a checkpoint holds, with each product's means, its count of samples
per pixel, as a part of its own.

This decision gives a render a lifecycle. Until now `umbra render` had two
outcomes: it rendered its frames, or it gave up. A render of a few hundred
frames runs for hours, often under a scheduler, in a container, or on a
machine that can be taken back, and everything it had not written was lost
when its process ended early, whatever ended it. This decision lets a run
stop and continue later, possibly on other machines, without losing what it
rendered, and lets a user end a run they no longer want without leaving
anything behind.

It builds on the sample passes of
docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md: the state
of a frame in progress is the films of its render products, the passes
each holds, and the passes still to render. Nothing else needs saving.

## A run and its states

A run is one `umbra render` over its frames, from its first frame to its
last, across every process that resumes it. Its states are:

- **pending**: started, loading the stage, before its first commit;
- **running**: rendering frames;
- **suspended**: stopped with a checkpoint, to be resumed;
- **completed**: every frame written; ends the run;
- **cancelled**: stopped by the user, nothing kept; ends the run;
- **failed**: stopped by an error, a crash or a kill; can be resumed from
  its last checkpoint.

```
            first commit          SIGINT
 pending ───────────────► running ───────► cancelled
                           │  ▲  │
                   SIGTERM │  │  │ last frame written
                   SIGTSTP │  │  └───────────────────► completed
                           ▼  │ --resume
                        suspended ───SIGINT (resumed)──► cancelled

 pending, running ──error, crash, kill──► failed ──--resume──► running
```

## Signals move a run from one state to another

umbra is a batch command, so the transitions are the signals a process
already receives and one option, not a control channel of their own:

- **SIGTERM or SIGTSTP suspends.** SIGTERM is what a system sends when it
  wants a process gone: `podman stop`, a shutdown, the preemption of a
  machine by a scheduler or a cloud. Those are the cases where losing hours
  of render would be worst. Ctrl-Z sends SIGTSTP and suspends the same way.
  Every device finishes the batch it holds and takes no other, the
  checkpoint is written, and umbra exits with status 75 (`EX_TEMPFAIL`: try
  again later).
- **SIGINT cancels.** Ctrl-C is the user saying they do not want the run.
  Every device finishes its batch, nothing of the frames in progress is
  written, the checkpoint is deleted, and umbra exits with status 130
  (128 + SIGINT, as a shell reports it). The frames written before stay.
- **A second signal while umbra suspends or cancels ends it at once**, as a
  failure: the last periodic checkpoint, if any, stays, so the run can still
  be resumed from it.
- **`--resume` resumes**: `umbra render --resume ...`, with the command of
  the run, continues it from the checkpoint at its default place, and
  `--resume=<file>` from the given one.

A worker of a distributed render
(docs/adr/0024-workers-find-their-coordinator-by-mdns.md) holds nothing a
checkpoint needs once its coordinator has its film. When its coordinator
suspends or cancels, the coordinator tells every worker the run ends; a
worker sends its film and its count, as when it leaves, and goes back to
discovery. When it suspends, the coordinator merges them into the
checkpoint. A periodic checkpoint asks each worker for its film so far, as
it asks the coordinator's devices for copies of theirs: the worker sends
it, with the ranges of passes it holds, between two of its batches
(docs/adr/0022-remote-devices-are-reached-over-tcp.md), so a crash of the
coordinator loses no more of what the workers rendered than of what its
own devices did.

## A checkpoint is one file

A checkpoint holds, for each frame in progress:

- the frame's number;
- for each of its render products, the films of every render var, merged
  from the devices' films as docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md
  merges them, as running means, with the number of passes they hold;
- the ranges of the passes the films hold, since the devices take passes in
  batches that need not end in order.

And for the run, its identity:

- umbra's version and commit;
- the render settings prim, which `--settings` may name;
- a digest of the contents of every layer of the stage;
- the size and modification time of every other file the render read, such
  as textures and volumes. Their contents can be tens of gigabytes, too much
  to digest at every checkpoint.

No other option of the command is part of it. `--frames` and `--step`
choose which frames a run renders, not what a frame looks like: a resume
is refused when the frames of the checkpoint are not among the frames to
render. `--devices` and `--cluster` choose who renders, and every device
renders the same image up to the rounding of the merge, so a run may resume
on other devices or with other workers. No remaining option changes an
image.

It is one file, not a directory: umbra writes it beside the old one, flushes
it, and renames it over the old one, so a crash in the middle of a write
leaves the previous checkpoint whole.

## The file is a multipart OpenEXR

The checkpoint is an OpenEXR file of several parts, written through OIIO
(docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md): one part per
render var of each product of each frame in progress, in float32, with the
lossless ZIP compression. The counts, the ranges of passes and the run's
identity are attributes of the parts' headers. OpenEXR requires the parts of
one file to share their display window, while the products of a run may
each have a resolution of their own: every part's display window is the
widest width and the tallest height among the products, its data window
its product's, and its product's resolution is an attribute too. A checkpoint can therefore
be opened in tev or read with `oiiotool --info` to see how far a suspended
run had come, and umbra adds no file format of its own.

The module `resume` (`src/resume/`) owns the file: its writing, its reading
back, and the comparison of the run's identity below.

## Where it is written, and when

The checkpoint is on by default: a user who does not know of it is the one
who would lose a night of render. Its default place is beside the first
image of the run, with `.checkpoint` appended to that image's path
(`renders/beauty.1001.exr.checkpoint`), on the disk where the render already
writes. `--checkpoint=<file>` puts it elsewhere, such as on a local disk when
the images go to a network mount, and `--checkpoint=none` turns it off.

umbra writes it:

- when the run suspends;
- every 10 minutes while the run renders, by default. A crash loses at most
  that much work. `--checkpoint-interval=<duration>` changes it.

A periodic checkpoint is taken from copies of the devices' films, made by
each device's host thread between two of its batches together with the
ranges of passes the copy holds, as the display copies them
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). A host
thread of its own merges the copies and writes the file. The devices never
wait for it, and nothing on the render's hot path reads or writes it
(docs/adr/0003-no-allocations-on-the-hot-path.md). Writing a checkpoint is
a phase of docs/adr/0023-phases-are-timed-and-reported.md, timed and
reported with its bytes. A checkpoint that takes more than 5% of the
interval is warned about, since it then costs the render time a user
notices.

When the run completes, its checkpoint is deleted: a checkpoint on disk
always means a run that has not finished.

## Resuming refuses a run that changed

A resumed run must render the image the run would have rendered had it not
stopped. Before it renders anything, `--resume` compares the identity of the
run in the checkpoint with that of the command and the stage as they are
now. If anything differs, umbra refuses, with an error that names what
changed, and there is no option to override it: a film whose samples came
from two versions of a scene is an image of neither, and nothing in the
image would say so. A user who changed the scene starts a new run.

A resumed run skips the frames written before the checkpoint, loads the
films of the frames in progress, and hands out the passes they do not hold
before new ones, as the returned ranges of
docs/adr/0024-workers-find-their-coordinator-by-mdns.md. Pass `s` is the
same computation wherever and whenever it runs, so the images of a resumed
run are those of a run that never stopped, up to the rounding of the merge.
The report of ADR 0023 appends to its file instead of truncating it.

## The checkpoint of a distributed render

In a distributed render (docs/adr/0035-only-the-render-node-renders.md) the
coordinator holds one film per product frame, into which the render nodes'
partial films fold as they arrive, every T or so. Everything a checkpoint
needs is therefore on the coordinator: it writes each product's current
film with the ranges of the passes folded into it, read between two folds,
and asks no render node for a copy; a render node holds nothing a
checkpoint needs beyond what its next film carries. The periodic
checkpoint is written on a thread of the coordinator's own, with no
message to any render node. What a render node rendered and had not sent
when the coordinator crashed is lost, at most about T of its work. The
format is unchanged.

Frames render one after another
(docs/adr/0036-frames-render-one-after-another.md): frame N is denoised and
written while N+1 renders. The checkpoint holds one frame, the current
one: a periodic checkpoint due while the frame before is written waits for
its write to end, so that each frame is in its files or in the checkpoint,
never half in each.

The signals reach the coordinator alone:

- **A suspend** hands out no more blocks, from the moment it is asked, and
  sends every render node `kStop`. Each finishes the batches its devices
  hold, sends its films, and leaves. Once every render node has left or is
  lost, every film it sent folded, the coordinator writes the checkpoint
  and the run ends, suspended. A render node that joins meanwhile is asked
  to stop at once.
- **A cancel** ends the run for every render node (`kEnd`) at once, and
  deletes the checkpoint.
- **The last render node lost**, in a run without a cluster to wait on for
  another, writes the checkpoint before the run fails, so that `--resume`
  takes it up.

A resumed run starts at the checkpoint's frame, each product frame's film
from the checkpoint's, and its ledger with the checkpoint's passes folded
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). The
render nodes that render the passes it lacks, their number, and the
cluster, may all differ from the first run's: a pass computes the same on
any of them. The coordinator holds no device and reads no texture, so its
checkpoint lists no file besides the layers, whose digests the coordinator
computes as it opens the stage.

## Considered options

- **Suspending in memory**, the process stopped with its devices and its
  memory held, then continued. Rejected: SIGSTOP and SIGCONT already do
  that, and it survives neither a reboot nor a move to other machines, the
  cases where a suspended render most needs to continue.
- **A control channel**, `umbra suspend <run>` over a local or network
  socket. Rejected: one more interface to keep, for nothing the signals do
  not do, and schedulers and container runtimes already speak signals.
- **A checkpoint only when suspending.** Rejected: a crash, an OOM kill or a
  power cut sends no signal, and would lose every pass of the frame.
- **Keeping the checkpoint when cancelling**, so an accidental Ctrl-C could
  be undone. Rejected: it blurs cancelling into suspending, and leaves
  checkpoints nobody removes.
- **Writing a partial image when cancelling.** Rejected: a noisy image under
  the name of the final one is easily taken for it.
- **`--resume --force` over a changed scene.** Rejected for the reason above.
- **A file format of umbra's own.** Rejected: it would be one more format to
  version, and no tool could open it.
- **Checkpoints every N passes, or sized to a share of the render time.**
  Rejected: the cost of a pass differs greatly between scenes, and what a
  user weighs is the time a crash would lose, which a fixed interval states.
