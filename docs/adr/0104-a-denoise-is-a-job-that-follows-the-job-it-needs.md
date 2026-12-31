# A denoise is a job that follows the job it needs

This decision revises
docs/adr/0054-penumbra-is-umbras-render-farm-manager.md. penumbra runs
`umbra denoise` and `umbra encode` as well as `umbra render`. A job has a kind,
and may follow another job, which ADR 0054 did not have: its queue had no order
between jobs but their age.

The maintainer decided this on 2026-12-30, in the triage of #1571. The rule
for a denoise task that exits with 75 was changed on 2026-12-30, in the triage
of #1641: such a task goes back into the queue, as a render's does, where it
was stopped before. The encode job was decided on 2026-12-30, in the triage of
#1573, and follows the denoise job in every rule that the two share.

## Why

A run never denoises its frames. `umbra denoise` denoises them once they are
on disk (docs/adr/0100-umbra-denoise-denoises-the-frames-on-disk.md). On a
farm, the frames of a shot render on many hosts, and the last of them may end
hours after the job was submitted. Someone would have to watch the render job,
and submit the denoise once it completed. A denoise that starts before then
leaves the late frames with their noise, and one whose render failed denoises
frames that nobody wants.

ADR 0054 left steps that are not renders to penumbra, once they are needed, and
named the encode of a movie as one. The denoise is the first, and the encode
follows it in the same way: a movie is made once every frame is rendered, and
denoised when it is to show the denoised frames
(docs/adr/0099-a-movie-has-one-name-and-an-encode-runs-on-a-farm.md).

## The decision

- **The render and the denoise are distinct jobs.** A job has a kind, `render`
  or `denoise`. `penumbra denoise <scene>` submits a denoise job, with the
  options of `umbra denoise` that choose its frames: `--render-settings`,
  `--root`, `--frames` and `--overwrite`. It takes `--devices`, `--image`,
  `--name` and `--wait` as `penumbra render` does. A denoise job has one task,
  with no run directory of its own, which runs `umbra denoise` with the job's
  options on one host. That host is of the job's kind of device, as for the
  tasks of a render (docs/adr/0089-a-penumbra-job-uses-one-kind-of-device.md).
- **A job may follow another job, by its number.** `--after=<job>` names it.
  The job that follows waits, and no host takes its task, until the job that it
  follows has ended. Then:

  | The job that it follows | The job that follows |
  | --- | --- |
  | completed | its task may be taken by a host |
  | is stopped | is stopped, without running |
  | failed, or a task of it was cancelled | fails, without running; the reason names the job |

  A job that ends so decides the jobs that follow it in turn. `penumbra stop`
  of a job stops the jobs that follow it, at once. Without `--after`, a denoise
  job may run at once, on the frames that are on disk.
- **A job follows only a job of its own scene, settings and root**, since it
  works on that job's frames. The engine refuses an `--after` that it does not
  know, a job of another scene, settings or root, and a job that ended without
  completing, which would leave the new job nothing to wait for.
- **A denoise job is checked before it is queued**, on the submitting machine,
  in the job's image, with `umbra denoise --dry-run`, as ADR 0054 decides for a
  render. The dry run reads no frame, so a denoise job can be checked before
  the render job has rendered anything.
- **The exit statuses of a denoise task:**

  | `umbra denoise` exits with | The task |
  | --- | --- |
  | 0 | is completed |
  | 75 | goes back into the queue, without counting a retry |
  | 1, a signal, or any other | goes back into the queue, up to `retries` times, and then has failed |
  | 2 | has failed |

  A task that goes back into the queue runs the same command again, which skips
  the frames that have the layer `umbraDenoise`. So it goes on where the last
  invocation stopped. umbra exits with 75 on SIGTERM, whether someone stopped
  the job or its host went down: a reboot, `penumbra host sync`, or the agent
  stopping. If someone stopped the task, every status but 0 leaves it stopped,
  as for every task. So only a stop that someone asked for stops a denoise, and
  the jobs that follow it wait while it is queued again.
- **Going on is submitting both again.** Rendering the scene again resumes the
  render job, as ADR 0054 decides, under a new number. A denoise job that was
  stopped with it is submitted again, after that new number. The engine does
  not move a job that follows onto the job that resumes the one it followed.
- **umbra and penumbra replace nothing that exists unless `--overwrite` is
  given**: neither a movie
  (docs/adr/0099-a-movie-has-one-name-and-an-encode-runs-on-a-farm.md) nor a
  layer. `penumbra denoise --overwrite` passes `--overwrite` to
  `umbra denoise`, which then denoises again the frames that have the layer.
- **The encode is a job of its own too**, of the kind `encode`.
  `penumbra encode <scene>` submits it, with the options of `umbra encode`:
  `--render-settings`, `--root`, `--layer` and `--overwrite`, and with
  `--after`, `--image`, `--name` and `--wait`, as `penumbra denoise` takes
  them. It follows a job by the rules above, and is checked before it is
  queued with `umbra encode --dry-run`, given `--overwrite` when the user gave
  it. The dry run refuses a movie that exists, so the job is not queued. Its
  one task, with no run directory, runs `umbra encode` with the job's options.
  `umbra encode` encodes on the CPU, so an encode job is a CPU job, and a host
  takes it as one (ADR 0089).
- **An encode task that goes on encodes every movie again.** Its invocations
  after the first pass `--overwrite`, whatever ended the one before. The check
  at submission refused any movie that was there, so a movie that exists is
  the task's own (ADR 0099). So that no other encode writes them meanwhile,
  the engine refuses an encode job of the scene, settings and root of an
  encode job still in the queue. Its exit statuses move it as those of a denoise
  task move a denoise: 0 completes it, 75 queues it again without counting a
  retry, 2 fails it, and 1, a signal, or any other retries it. If someone
  stopped it, every status but 0 leaves it stopped.
- **The HTTP API takes the kind and the job to follow** with a submission. A
  denoise job and an encode job come without tasks, and the engine makes their
  one task. An encode job also takes its `layer`.

```text
penumbra render  shot010.usda --frames=1..240     job 12: 240 tasks
penumbra denoise shot010.usda --after=12          job 13: waits for job 12
penumbra encode  shot010.usda --after=13          job 14: waits for job 13
        12 completed  ──▶  13 runs umbra denoise on one host
        13 completed  ──▶  14 runs umbra encode on one CPU host
        12 stopped    ──▶  13 stopped  ──▶  14 stopped
        12 failed     ──▶  13 failed: job 12, which it follows, failed
                           14 failed: job 13, which it follows, failed
```

## Considered options

- **A denoise step inside the render job**, run by the engine once the job's
  last task completed. Rejected: the job would hold tasks of two commands, each
  with its own exit statuses and its own kind of device. Its state, its stop and
  its resume would each need a rule for the step. Two jobs keep each one plain,
  and a denoise can be submitted on its own, after a render submitted by hand.
- **A denoise of each frame in the task that rendered it.** Rejected: a frame's
  denoise would be tied to its render again, which ADR 0100 undoes, and a
  denoise that looks at a frame's neighbors needs them all on disk.
- **Moving the dependency to the job that resumes a render**, so that a stopped
  denoise job would follow the new render job by itself. Rejected for now: the
  engine would have to tell which job resumes which. Submitting both again says
  it plainly.
- **Dependencies on several jobs, or on single tasks.** Rejected for now: one
  job to follow covers a render followed by its denoise, then by its encode.
- **A job that renders, denoises and encodes in one submission.** Rejected for
  now: three submissions, each after the one before, say the same with the
  rules above, and each can be submitted on its own.
- **A failed job followed lets the job after it run.** Rejected: the denoise of
  frames that a failed render left would hide the failure. The failure names the
  job followed, and submitting the denoise without `--after` runs it on the
  frames that are there.

## Consequences

- The engine's database holds the kind of each job, the job that it follows,
  and the options of a denoise and of an encode. Its HTTP API takes them with a
  submission, and its views show them. `penumbra status` shows each job's kind
  and the job that it follows, and for a job that waits, the job that it waits
  for.
- The task of a denoise job has no frames and no run directory. Two denoise jobs
  of one scene may be queued at once. `umbra denoise` leaves alone a frame that
  changed while it denoised it, and its figures have no lock, so a user runs
  one at a time.
- A denoise with `--overwrite` that is tried again, or queued again after a
  75, denoises every frame again, since `--overwrite` is part of the job. A
  host that goes down mid-denoise costs such a job every frame it denoised.
- `penumbra encode` follows a denoise job, or a render job, in the same way:
  one more kind of job, with its own task and its own command. A host that goes
  down mid-encode costs the job every movie it encoded, since the next
  invocation encodes them all again.
