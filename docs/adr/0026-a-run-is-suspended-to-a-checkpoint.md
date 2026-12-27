# A run is suspended to a checkpoint, resumed from it, or cancelled

Later decisions revise this one:

- docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md. Each unfinished
  frame has a checkpoint of its own, `checkpoint.<frame>`. A suspend also writes
  the images of the frame in progress. A cancel deletes nothing, so a cancelled
  run can be resumed.
- docs/adr/0089-a-penumbra-job-uses-one-kind-of-device.md. The kind of device, CPU
  or GPU, is part of the run's identity.
- docs/adr/0030-a-run-writes-into-its-own-directory.md. The checkpoint is
  the file `checkpoint` in the run's directory. `--checkpoint=<file>` and
  `--resume=<file>` are gone. `--checkpoint=none` is `--no-checkpoint`.
- docs/adr/0027-devices-run-one-frame-ahead.md. A checkpoint holds up to
  two frames in progress. ADR 0027 is superseded by
  docs/adr/0036-frames-render-one-after-another.md, under which a
  checkpoint holds one frame.
- The distributed render of docs/adr/0035-only-the-render-node-renders.md
  and docs/adr/0036-frames-render-one-after-another.md, as **The checkpoint
  of a distributed render** below says. The coordinator writes the
  checkpoint from its own films. It asks no render node for a copy, and
  holds one frame in the checkpoint. A suspend stops every render node and
  waits for their films. A run without a cluster that loses its last render
  node writes the checkpoint before it fails.
- docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md:
  - Every run writes its checkpoint every 15 minutes, a fixed interval.
  - `--no-checkpoint` and `--checkpoint-interval` are gone.
  - A run resumes whenever its run directory holds a checkpoint, without
    `--resume`.
  - A checkpoint of a run that changed is refused and kept. The error says
    to remove the run directory.
  - SIGINT cancels only once a second SIGINT within 5 seconds confirms it.
  - A suspend says that the same command resumes the run.
  - A second signal no longer ends umbra at once. Once a run suspends or
    cancels, SIGINT, SIGTERM and SIGTSTP change nothing. Only SIGQUIT ends
    it at once.
- docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md. With
  each product's means, a checkpoint holds the product's count of samples
  per pixel, as a part of its own.

This decision gives a render a lifecycle. Until now `umbra render` had two
outcomes: it rendered its frames, or it gave up. A render of a few hundred
frames runs for hours. It often runs under a scheduler, in a container, or
on a machine that can be taken back. Everything it had not written was lost
when its process ended early, whatever ended it. This decision lets a run
stop and continue later, possibly on other machines, without losing what it
rendered. It also lets a user end a run they no longer want without leaving
anything behind.

It builds on the sample passes of
docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md. The state
of a frame in progress is three things: the films of its render products,
the passes each film holds, and the passes still to render. Nothing else
needs saving.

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

umbra is a batch command. So the transitions are the signals a process
already receives, and one option. They are not a control channel of their
own.

- **SIGTERM or SIGTSTP suspends.** A system sends SIGTERM when it wants a
  process gone: `podman stop`, a shutdown, the preemption of a machine by a
  scheduler or a cloud. Those are the cases where losing hours of render
  would be worst. Ctrl-Z sends SIGTSTP and suspends the same way. Every
  device finishes the batch it holds and takes no other. umbra writes the
  checkpoint and exits with status 75 (`EX_TEMPFAIL`: try again later).
- **SIGINT cancels.** Ctrl-C is the user saying they do not want the run.
  Every device finishes its batch. umbra writes nothing of the frames in
  progress and deletes the checkpoint. It exits with status 130 (128 +
  SIGINT, as a shell reports it). The frames written before stay.
- **A second signal while umbra suspends or cancels ends it at once**, as a
  failure. The last periodic checkpoint, if any, stays. So the run can
  still be resumed from it.
- **`--resume` resumes.** `umbra render --resume ...`, with the command of
  the run, continues the run from the checkpoint at its default place.
  `--resume=<file>` continues it from the given checkpoint.

A worker of a distributed render
(docs/adr/0024-workers-find-their-coordinator-by-mdns.md) holds nothing a
checkpoint needs once its coordinator has its film. When the coordinator
suspends or cancels, it tells every worker the run ends. A worker then
sends its film and its count, as when it leaves, and goes back to
discovery. When the coordinator suspends, it merges them into the
checkpoint.

A periodic checkpoint asks each worker for its film so far, as it asks the
coordinator's devices for copies of theirs. The worker sends its film, with
the ranges of passes it holds, between two of its batches
(docs/adr/0022-remote-devices-are-reached-over-tcp.md). So a crash of the
coordinator loses no more of what the workers rendered than of what its own
devices did.

## A checkpoint is one file

A checkpoint holds, for each frame in progress:

- the frame's number;
- for each of its render products, the films of every render var, as
  running means, with the number of passes they hold. They are merged from
  the devices' films as
  docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md merges
  them;
- the ranges of the passes the films hold, since the devices take passes in
  batches that need not end in order.

It also holds the run's identity:

- umbra's version and commit;
- the render settings prim, which `--settings` may name;
- a digest of the contents of every layer of the stage;
- the color configuration: a digest of the OpenColorIO config that converts the
  stage's colors, and where it was read from. Both are compared;
- the size and modification time of every other file the render read, such
  as textures and volumes. Their contents can be tens of gigabytes, too much
  to digest at every checkpoint.

No other option of the command is part of the identity:

- `--frames` and `--step` choose which frames a run renders, not what a
  frame looks like. A resume is refused when the frames of the checkpoint
  are not among the frames to render.
- `--devices` and `--cluster` choose who renders. Every device renders the
  same image up to the rounding of the merge. So a run may resume on other
  devices or with other workers.
- No remaining option changes an image.

The checkpoint is one file, not a directory. umbra writes it beside the old
one, flushes it, and renames it over the old one. So a crash in the middle
of a write leaves the previous checkpoint whole.

## The file is a multipart OpenEXR

The checkpoint is an OpenEXR file of several parts, written through OIIO
(docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md). It has one
part per render var of each product of each frame in progress. Each part is
in float32, with the lossless ZIP compression. The counts, the ranges of
passes and the run's identity are attributes of the parts' headers.

OpenEXR requires the parts of one file to share their display window. But
the products of a run may each have a resolution of their own. So:

- every part's display window is the widest width and the tallest height
  among the products;
- a part's data window is its product's;
- the product's resolution is an attribute too.

A user can therefore open a checkpoint in tev, or read it with
`oiiotool --info`, to see how far a suspended run had come. umbra adds no
file format of its own.

The module `resume` (`src/resume/`) owns the file: its writing, its reading
back, and the comparison of the run's identity below.

## Where it is written, and when

The checkpoint is on by default. A user who does not know of it is the one
who would lose a night of render. Its default place is beside the first
image of the run, with `.checkpoint` appended to that image's path
(`renders/beauty.1001.exr.checkpoint`). That is on the disk where the
render already writes. `--checkpoint=<file>` puts it elsewhere, such as on
a local disk when the images go to a network mount. `--checkpoint=none`
turns it off.

umbra writes it:

- when the run suspends;
- every 10 minutes while the run renders, by default. A crash loses at most
  that much work. `--checkpoint-interval=<duration>` changes it.

A periodic checkpoint is taken from copies of the devices' films. Each
device's host thread makes its copy between two of its batches, together
with the ranges of passes the copy holds. It copies them as the display
does (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). A
host thread of its own merges the copies and writes the file. The devices
never wait for it. Nothing on the render's hot path reads or writes it
(docs/adr/0003-no-allocations-on-the-hot-path.md).

Writing a checkpoint is a phase of
docs/adr/0023-phases-are-timed-and-reported.md, timed and reported with its
bytes. umbra warns about a checkpoint that takes more than 5% of the
interval. Such a checkpoint costs the render time a user notices.

When the run completes, umbra deletes its checkpoint. So a checkpoint on
disk always means a run that has not finished.

## Resuming refuses a run that changed

A suspend stops the work in progress, and a resume takes it up again. Neither
is an occasion to change the run. A resumed run must render the image the run
would have rendered had it not stopped. Before it renders anything, `--resume` compares two identities:
the run's in the checkpoint, and that of the command and the stage as they
are now. If anything differs, umbra refuses, with an error that names what
changed. No option overrides it. A film whose samples came from two
versions of a scene is an image of neither, and nothing in the image would
say so. A user who changed the scene starts a new run.

A resumed run does three things:

1. It skips the frames written before the checkpoint.
2. It loads the films of the frames in progress.
3. It hands out the passes they do not hold before new ones, as the
   returned ranges of docs/adr/0024-workers-find-their-coordinator-by-mdns.md.

Pass `s` is the same computation wherever and whenever it runs. So the
images of a resumed run are those of a run that never stopped, up to the
rounding of the merge. The report of ADR 0023 appends to its file instead
of truncating it.

## The checkpoint of a distributed render

In a distributed render (docs/adr/0035-only-the-render-node-renders.md),
the coordinator holds one film per product frame. The render nodes' partial
films fold into it as they arrive, every T or so. So everything a
checkpoint needs is on the coordinator. The coordinator writes each
product's current film with the ranges of the passes folded into it. It
reads them between two folds. It asks no render node for a copy. A render
node holds nothing a checkpoint needs beyond what its next film carries.

The coordinator writes the periodic checkpoint on a thread of its own, with
no message to any render node. The coordinator may crash. What a render
node rendered and had not sent is then lost, at most about T of its work.
The format is unchanged.

Frames render one after another
(docs/adr/0036-frames-render-one-after-another.md). Frame N is denoised and
written while N+1 renders. The checkpoint holds one frame, the current one.
A periodic checkpoint may fall due while the frame before is written. It
then waits for that write to end. So each frame is in its files or in the
checkpoint, never half in each.

The signals reach the coordinator alone:

- **A suspend** hands out no more blocks, from the moment it is asked. It
  sends every render node `kStop`. Each render node finishes the batches
  its devices hold, sends its films, and leaves. The coordinator waits
  until every render node has left or is lost, and every film it sent has
  folded. The coordinator then writes the checkpoint, and the run ends,
  suspended. A render node that joins meanwhile is asked to stop at once.
- **A cancel** ends the run for every render node (`kEnd`) at once. It
  deletes the checkpoint.
- **The last render node lost**, in a run without a cluster to wait on for
  another, writes the checkpoint before the run fails. So `--resume` takes
  it up.

A resumed run starts at the checkpoint's frame. Each product frame's film
starts from the checkpoint's. Its ledger starts with the checkpoint's
passes folded
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). The
render nodes that render the passes it lacks may differ from the first
run's. So may their number, and the cluster. A pass computes the same on
any of them.

The coordinator holds no device and reads no texture. So its checkpoint
lists no file besides the layers and the color configuration. The coordinator
computes their digests as it opens the stage.

## Considered options

- **Suspending in memory**: the process stopped with its devices and its
  memory held, then continued. Rejected. SIGSTOP and SIGCONT already do
  that. It survives neither a reboot nor a move to other machines. Those
  are the cases where a suspended render most needs to continue.
- **A control channel**, `umbra suspend <run>` over a local or network
  socket. Rejected. It is one more interface to keep, for nothing the
  signals do not do. Schedulers and container runtimes already speak
  signals.
- **A checkpoint only when suspending.** Rejected. A crash, an OOM kill or
  a power cut sends no signal, and would lose every pass of the frame.
- **Keeping the checkpoint when cancelling**, so an accidental Ctrl-C could
  be undone. Rejected. It blurs cancelling into suspending, and leaves
  checkpoints nobody removes.
- **Writing a partial image when cancelling.** Rejected. A noisy image
  under the name of the final one is easily taken for it.
- **`--resume --force` over a changed scene.** Rejected for the reason
  above.
- **A file format of umbra's own.** Rejected. It would be one more format
  to version, and no tool could open it.
- **Checkpoints every N passes, or sized to a share of the render time.**
  Rejected. The cost of a pass differs greatly between scenes. What a user
  weighs is the time a crash would lose, which a fixed interval states.
