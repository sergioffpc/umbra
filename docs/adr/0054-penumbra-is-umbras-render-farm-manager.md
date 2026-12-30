# penumbra is umbra's render farm manager

Revised by
docs/adr/0089-a-penumbra-job-uses-one-kind-of-device.md: a job
renders on CPUs or on GPUs, and a host takes only the tasks it can render.

Revised by
docs/adr/0104-a-denoise-is-a-job-that-follows-the-job-it-needs.md: a job
renders or denoises, and may follow another job by its number.

A render farm runs `umbra render --frames=A..B` on many machines. Each
machine renders frames of its own, in a run directory of its own
(docs/adr/0030-a-run-writes-into-its-own-directory.md). Something has to
do three things:

- split a shot into those runs;
- hand the runs to the machines that are free;
- act on how each run ends.

umbra leaves that to whatever runs it. umbra has no time limit of its own.
It suspends on SIGTERM, and its exit status says what to do next
(docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md).

A farm manager that runs any command has to be told three things about
each command:

- what its exit statuses mean;
- how to stop it without losing work;
- how to resume it.

Its job descriptions grow a language of their own to say so. A farm
manager that runs only umbra knows all of that already, from umbra's
contract. The less it has to be told, the less it can be told wrong.

## The decision

- **penumbra is umbra's render farm manager**, and runs nothing but umbra.
  It is a Python project in `apps/penumbra`, beside `apps/umbra`. It is
  released with umbra and versioned with it.
- **A job** is what a user submits. It holds a scene, a chunk size, and the
  options of `umbra render` that choose its frames and where they go
  (`--frames`, `--step`, `--settings`, `--root`). penumbra splits the job's
  frames into **tasks** of `--chunk` consecutive frames, one by default.
  Each task is one run, `umbra render --frames=a..b`, with its own run
  directory. Each process that runs a task on a host is an **invocation**
  of it. A task suspended and resumed, or retried, has several.
- **The queue is first in, first out.** Hosts take the tasks of the oldest
  job first, in the order of its frames. There are no priorities and no
  preemption. Small chunks keep every host busy and the tail of a job
  short. The last frames are spread over as many hosts as there are tasks
  left.
- **A host runs one task at a time.** `umbra render` renders on every
  device of its machine. So a host is one slot, and any host may take any
  task.
- **penumbra behaves as umbra does, across the farm.** Rendering a job
  again with the same options resumes it, as running `umbra render` again
  does. The run directories decide which tasks are done
  (docs/adr/0056-a-tasks-run-directory-decides-its-state.md). penumbra
  never deletes a file. It never cancels a run, since cancelling deletes
  the run's checkpoint
  (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
- **Its commands are five**:

  | Command | What it does |
  | --- | --- |
  | `penumbra render <scene> [options]` | Validates the job and queues it, or resumes it |
  | `penumbra status [job]` | The jobs, or the tasks of one |
  | `penumbra log [job\|task] [-f]` | The output of a task's invocations, or of a job's tasks as they run |
  | `penumbra stop <job\|task>` | Suspends the running tasks and takes the job or task out of the queue |
  | `penumbra host [disable\|enable <host>]` | The hosts, or takes one out of the farm and back |

  `stop` suspends with SIGTERM. Each run writes its checkpoint, exits with
  75, and keeps everything it wrote. Rendering a stopped job again resumes
  it.
- **A job is checked before it is queued.** `penumbra render` runs
  `umbra render --dry-run` with the job's options. It runs on the
  submitting machine, in the job's image
  (docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md). The
  dry-run does the following:
  - opens the stage and its render settings, without loading payloads;
  - makes every check `umbra render` makes before it renders;
  - writes nothing;
  - prints one line of JSON: the scene's name, the settings' name, the run
    directories' parent and the time codes it would render.

  penumbra splits those time codes into tasks. It names each task's run
  directory as umbra does, `<a>-<b>` or `<a>-<b>x<step>`. A job the
  dry-run refuses is never queued, and its message is umbra's.
- **`penumbra render --wait`** waits for the job and exits as
  `umbra render` would:
  - 0 when every task completed;
  - 75 when it was stopped;
  - 1 when a task failed;
  - 2 when the job was refused.
- **The engine's HTTP API does what the command line does**, for scripts
  and tools of a pipeline. The API is public and documented: the engine
  serves its OpenAPI description. Each command is one call of it, or a few.
  The command line is one more client.

  A job rendered through the API comes resolved. The client gives its
  image digest, its tasks, their frames and their run directories. The
  engine does not check the job again. Checking it is the client's job, as
  `penumbra render` checks it. The engine refuses only what its own state
  shows:
  - a call without the farm token;
  - a job whose run directories belong to a job still in the queue.

## Considered options

- **A general farm manager.** It would run a tree of tasks of any command.
  The job would describe each command's exit statuses, signals and
  resumes. Rejected: every job would restate umbra's contract, and could
  restate it wrong. A step that is not a render can be added to penumbra
  when it is needed. Encoding the job's movie with `umbra encode` is one
  such step.
- **Clusters as tasks.** A coordinator would render a task, with the
  render nodes that join it on other hosts. That would serve heavy frames,
  or help the last tasks of a job finish. Rejected for now: the coordinator
  folds a film from every render node every film interval. So its network
  and its folding grow with the number of render nodes. Small chunks
  shorten the tail without either.
- **Priorities, fair share between users, and preemption.** Rejected for
  now: a queue in the order of submission is enough for one team. Each
  would also have to be explained and tuned.
- **Matching tasks to hosts** by what they provide, such as GPUs or
  memory. Rejected for now: the farm is taken as uniform. A host without a
  GPU renders the same images more slowly.
- **Separate commands to suspend, resume, retry and cancel.** Rejected:
  each pair would need explaining, and cancelling would delete
  checkpoints. One way to stop and one way to start cover them.
- **Checking the job on the farm**, as its first task. Rejected: the
  submitter would wait for a free host to learn of a mistake. The
  submitting machine already has to see the farm's paths.
- **The engine checking every job its API is given.** It would check on a
  free host, whether or not the command line already checked the job.
  Rejected: the check would run twice for the command line, and on the
  farm for every client. A client of the API is a program written for the
  farm, and it can check as the command line does.
- **penumbra in a repository of its own, or at the top of this one.**
  Rejected: penumbra is released, versioned and tested with umbra. It is
  an application beside `apps/umbra`.

## Consequences

- `umbra render` gains `--dry-run`. penumbra needs it before it can queue a
  job.
- `apps/` holds a Python project. The checks that take `apps/` for umbra's
  C++ leave `apps/penumbra` out. The build does not configure it.
  `apps/penumbra` has tests of its own, where `apps/umbra` has none.
- The submitting machine needs podman, the job's image, and the farm's
  shared paths at the same places as the hosts.
- A client of the API that skips the checks can queue a job the hosts will
  refuse. Each of the job's tasks then fails at once, with umbra's usage
  error in its output.
- The glossary gains job, task, invocation, host, engine and agent when
  penumbra's code does. A job is not a run: it is the runs of its tasks.
- A job's tail is as short as its chunks. A heavy single frame still
  renders on one host.
