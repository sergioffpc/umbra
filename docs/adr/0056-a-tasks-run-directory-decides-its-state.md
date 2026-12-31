# A task's run directory decides its state

Revised by
docs/adr/0089-a-penumbra-job-uses-one-kind-of-device.md: a run
directory rendered on the other kind of device is refused.

Revised by docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md. A task's
checkpoints are `checkpoint.<frame>`, one for each unfinished frame, and any of
them makes the task resume.

Rendering a penumbra job again resumes it
(docs/adr/0054-penumbra-is-umbras-render-farm-manager.md). So penumbra has
to know which of its tasks are done, which have a checkpoint to resume, and
which have not started.

umbra decides the same thing for one run by what its run directory holds
(docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md):

- missing or empty: the run starts;
- holding a checkpoint: the run resumes;
- holding anything else: the run is refused.

umbra does not tell a run that completed from one that crashed before its
first checkpoint. Both hold frames and no checkpoint, and umbra refuses
both. umbra never takes a frame it cannot tell is finished for one that is.

A task can tell them apart, because its frames are known. The run writes
each frame's `stats.<frame>.json` once all of that frame's products are
written. It writes the stats file whole, under a temporary name it then
renames (docs/adr/0023-phases-are-timed-and-reported.md, as revised by
docs/adr/0030-a-run-writes-into-its-own-directory.md). So a frame whose
stats file is there was written in full.

## The decision

- **`penumbra render` reads each task's run directory** before it queues
  the job, and decides:

  | The run directory holds | The task |
  | --- | --- |
  | no checkpoint, and a stats file for every frame of the task | completed: it is not queued |
  | a checkpoint | queued, and resumes |
  | nothing, or does not exist | queued, and starts |
  | anything else | refused, with the job |

  A job with a task refused is not queued. `penumbra render` names each
  such run directory. It says to remove the directory to render the task
  again, as umbra would.
- **The run directories are the job.** Rendering the scene again with the
  same options and chunk size names the same run directories. It resumes
  the job wherever it stopped:
  - after `penumbra stop`;
  - after a task failed and its cause was fixed;
  - after the engine forgot the job.

  A job whose run directories belong to a job still in the queue is
  refused.
- **Only umbra writes into a run directory.** penumbra keeps its own state,
  and its invocations' output, in the engine.

## Considered options

- **The engine's memory of the job**: the tasks it saw complete are done.
  Rejected: that memory holds only as long as the engine keeps the job. A
  second record of what the disk already says can also disagree with the
  disk.
- **A file that marks a run completed**, written by umbra. Rejected: the
  stats files already say it, frame by frame. A new file would change what
  umbra's run directory holds.
- **A digest of each product in its stats file**, checked before a task is
  taken as done. Rejected: each render would read every image of the job
  from the shared disk. Rendering the frame again could not repair a
  mismatch, since its run directory refuses a new run.

## Consequences

- The engine's retention of finished jobs bounds only what
  `penumbra status` and `penumbra log` can show. It never bounds what can
  be resumed.
- A frame whose stats file could not be written leaves its task not
  completed and its run directory refused. The task renders again only
  once that directory is removed. So penumbra never takes an unfinished
  frame for a finished one.
- The submitting machine reads every run directory of the job. It can,
  since it sees the farm's shared paths for the dry-run.
