# A suspend does not wait for a render node that hangs

Revises docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md. A
suspend waits at most 15 s for a render node that sends no part of its films.

## Why

A suspend asks every render node to stop (`kStop`), and ends once none is left
in the run (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). Each render
node finishes the step that its devices are on, sends its films, and leaves.

A render node sends its heartbeats from a thread of their own
(include/umbra/network/protocol/liveness.h). So a render node whose device
hangs, on a file that never answers or in a driver, is never silent. It sent
no film and never left, and the coordinator node waited for it without end.
The checkpoint of the suspend was never written. The scheduler's SIGKILL then
ended the run. The run resumed from its last periodic checkpoint, up to 15
minutes old, though every other render node had sent its films.

ADR 0053 left the time of a suspend open: "umbra does not say how long a
suspend will take". One render node that no longer moved made that time
endless.

The learning phase had the same wait
(docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md). The
coordinator node waited for the light samples of a round for as long as it
heard the own render node.

## The decision

- **A render node asked to stop has 15 s to send a part of its films.** A part
  is the announcement of a film (`kFilmReady`), its header or one of its
  chunks. Each part starts the 15 s again. A heartbeat does not: it says that
  the process runs, and nothing of its devices.
- **The time that a film waits for its turn does not count.** The coordinator
  node takes one film of a product at a time
  (include/umbra/contract/film/product_film.h). A render node that has
  announced a film, and holds no grant, waits for the coordinator node. Its
  15 s start when its grant comes.
- **After 5 s the coordinator node warns, and after 15 s it loses the render
  node.** The loss is that of a silent render node. The connection closes, the
  film that was arriving is dropped, and the passes in no folded film return.
  The run then suspends with what the other render nodes sent: it writes the
  checkpoint and the images, and exits with 75.
- **A round of the learning phase has the same 15 s.** When the own render
  node sends no chunk of the round's light samples, nor of its small images,
  for 15 s, the phase fails, and the run with it. The run writes the
  checkpoint of the frame, as for any frame that ends on an error.
- **The numbers are fixed.** 15 s is three times the silence that loses a
  render node (`kSilence`). A device that works sends a part within seconds.
  With `kStop`, each GPU and each thread of a CPU device finishes its step of
  16 passes and no more. A round's light samples come one band of a small
  image at a time, and a band that found no light sends a chunk with no
  sample, so that it counts. 15 s also fit in the 30 s that Slurm and
  Kubernetes leave by default between SIGTERM and SIGKILL, with time left to
  write the checkpoint.

## Considered options

- **Fall back to the last periodic checkpoint.** The run would stop waiting
  and keep what it had on disk. That throws away up to 15 minutes of every
  render node's work for one that hangs. The films that the others sent are
  already folded, and a new checkpoint costs only its write.
- **One bound for the whole suspend.** The films of a product arrive one at a
  time, and a large film takes its time. A bound on the whole suspend would
  cut off render nodes that are sending. A bound on each render node's
  silence about its films grows with the cluster, and no render node that
  works meets it.
- **Count the passes that a heartbeat reports.** After `kStop` a device
  finishes one step at most, so that count moves once. It says nothing of the
  films, which are what the checkpoint needs.
- **An option for the bound.** The silence that loses a render node is fixed
  too. A scheduler's grace period is the setting that a farm already has.
- **Leave it to the scheduler's SIGKILL.** This is what ADR 0053 implied. It
  loses the work since the last periodic checkpoint whenever one render node
  hangs.

## Consequences

- ADR 0053 said that umbra does not say how long a suspend takes. It now says
  how long one render node may hold it: 15 s with no part of a film. The grace
  period of a scheduler has to cover that, the fold of the films, and the
  write of the checkpoint.
- A render node lost this way still runs on its machine, with a device that
  hangs. SIGUSR1 shows where. The render node that `umbra render` forked is
  killed as before: the command waits at most 10 s for it once the run is
  over, then kills it (apps/umbra/commands/render.cc). The checkpoint is on
  disk, and the line `Suspended:` logged, before that wait. So `umbra render`
  may exit up to 10 s after that line, and a SIGKILL in those seconds loses
  the exit status 75, and nothing of the run.
- A render node that works may be lost this way too. It leaves (`kBye`) only
  once it has synced the frame after, which may take longer than 15 s after
  its last film. Its films are folded by then, so the run loses no pass of
  it. The warning names it as lost all the same.
- A device that needs more than 15 s for one step, or for one band of a small
  image, is taken for one that hangs. A step that waits that long on a file,
  for example a texture on a mount that stalls, is such a case. The render
  node is lost, and the run resumes without the passes of that step.
- docs/architecture.md and apps/umbra/README.md say the bound, beside the
  rules of silence and the grace period.
