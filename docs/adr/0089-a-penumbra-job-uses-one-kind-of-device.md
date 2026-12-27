# A penumbra job uses one kind of device

This decision revises four others:

- docs/adr/0054-penumbra-is-umbras-render-farm-manager.md. A job has a kind of
  device, and a host takes only the tasks whose kind it has. Any host may no
  longer take any task.
- docs/adr/0056-a-tasks-run-directory-decides-its-state.md. A run directory
  rendered on the other kind of device is refused.
- docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md. The kind of device is part
  of a run's identity. A run may still resume on other devices of its kind.
- docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md. Only the
  container of a GPU job's task gets the host's GPUs. The agent also runs a
  container of its own, in which umbra counts the GPUs.

## Why

A run uses CPU devices or GPU devices, and never both
(docs/adr/0088-a-product-renders-in-a-short-sweep-and-a-long-one.md). The two do
not render quite alike, for example at the edge of a curve.

A job is many runs, one for each task. If some of them ran on CPUs and others on
GPUs, the difference would show between two frames of one animation, as a flicker.

ADR 0054 took the farm as uniform: a host without a GPU rendered the same images,
only more slowly. That no longer holds. A run on GPUs cannot start on such a host.

## The decision

- **The kind belongs to the job.** `penumbra render --devices=all,gpu` submits a
  job for GPUs. `--devices=all,cpu` submits one for CPUs, and is the default. Every
  task of the job renders on that kind, from its first invocation to its last. A
  job's kind never changes once it is queued.
- **penumbra passes the kind to umbra**, in the same words, `all,cpu` or `all,gpu`. A
  task then uses every device of that kind on its host. `penumbra render` refuses
  the name of one device, such as `gpu0`, since the hosts of a farm differ. It
  refuses `none` too, since a task renders on its own host.
- **A host takes only what it can render.** Each agent tells the engine how many
  GPUs of its host umbra can use:

  | Host | Takes |
  | --- | --- |
  | without a GPU | tasks of CPU jobs |
  | with a GPU | tasks of GPU jobs first; tasks of CPU jobs when no task of a GPU job waits |

  Within a kind, the queue stays first in, first out.
- **umbra counts the GPUs.** The agent runs `umbra devices --json` in a container of
  the farm's image, with the host's GPUs, and counts the GPUs of the answer. The
  engine tells the agent which image that is. A host that shows no NVIDIA device
  file has 0 GPUs, and asks nothing. Until the answer comes, the host has 0 GPUs and
  takes CPU tasks, so its heartbeats never wait for a download. When the question
  fails, the agent logs why and asks again a minute later. The agent does not judge a
  GPU itself, since only umbra knows what it needs.
- **A CPU job uses only the CPUs of a host with GPUs.** Its container is not given
  the GPUs.
- **A host still runs one task at a time**, whatever its kind.
- **A job for GPUs waits for a host with a GPU**, and never moves to CPUs. When no
  enabled host has one, `penumbra status` says that the job waits for it.
- **A run directory keeps its kind.** A frame's stats file names the devices that
  rendered it, and `penumbra render` reads them there. A checkpoint holds the kind
  of its run, in a format that is umbra's own. So `umbra render --dry-run` gives the
  kind of each checkpoint in the settings' directory, which it reads from the
  header. A damaged checkpoint has no kind there, and does not fail the dry run. The
  run that resumes from it says what is wrong. `penumbra render` refuses a job when
  one of its run directories holds work of the other kind, and names the directory.
  So a job that was stopped on GPUs cannot go on with CPUs. To change the kind,
  submit the scene with another `--root`.

```text
 job 12, for GPUs  ──▶  gpu01, gpu02
 job 13, for CPUs  ──▶  cpu01, cpu02, cpu03
                        and gpu01, gpu02 once no task of job 12 waits
```

## Considered options

- **Each host renders with what it has.** The farm would be busy with any job. But
  one animation would mix frames of both kinds.
- **A GPU job falls back to CPUs when no GPU is free.** It would finish sooner, and
  mix the kinds in the same way.
- **Hosts with a GPU take only GPU jobs.** A GPU job would never wait for a CPU
  task to end. But those hosts would stand idle whenever no GPU job is queued.
- **A CPU task and a GPU task on one host at once.** Neither the CPU nor the GPU
  would stand idle. But the host would hold two scenes in memory, and a run on GPUs
  needs the CPU to prepare its frames. It can be looked at again once both are
  measured.
- **A GPU job suspends the CPU task of a host with a GPU.** The GPU job would start
  sooner. That is preemption, which ADR 0054 leaves out.

## Consequences

- A job sent without `--devices` renders on CPUs, on every host of the farm.
- A GPU job that arrives while the hosts with GPUs render CPU tasks waits for those
  tasks to end. Small chunks shorten that wait.
- During a GPU task, the host's CPU does little. During a CPU task, its GPUs do
  nothing.
- GPU jobs that keep coming keep the hosts with GPUs away from an older CPU job.
  The hosts without a GPU go on with it. On a farm where every host has a GPU, that
  CPU job waits until no GPU task is left in the queue.
- A host may have a GPU that umbra cannot use, since it is too old or its driver is.
  Such a host counts 0 GPUs, and takes CPU tasks.
- A host with a GPU takes a CPU task first if the answer of umbra comes after the
  first request for work. GPU tasks wait on that host until the CPU task ends.
- An agent counts the GPUs once, as it starts. After a change of a GPU or its
  driver, someone restarts the agent.
- The engine's database holds the kind of each job, and its HTTP API takes it with a
  submission.
