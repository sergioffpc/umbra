# A render time limit

`umbra render` has no option or attribute that gives a run a budget of
time, such as Arnold's `max_render_seconds`. A run's time is limited from
outside, by SIGTERM, which suspends it.

## Why this is out of scope

How long a render may take is decided by what runs it. On a farm, that is
the job scheduler: it weighs the queue, priorities, preemption and the end
of a slot, and it already holds the process. On a workstation, it is the
user. Both can end a render with SIGTERM, and umbra already answers SIGTERM
with everything a time limit would do: it hands out no more samples, folds
what its render nodes rendered, writes the checkpoint and the frames done,
and exits with 75, and the same command resumes it.

```sh
timeout --preserve-status -s TERM -k 10m 8h umbra render scene.usda   # exit 75
umbra render scene.usda                                               # the rest
```

A budget inside umbra as well would be a second place that decides the
same thing, which the scheduler would have to keep in step with its own.
What umbra would add, a line naming the limit and a clock that starts with
the coordinator, is not worth that. The contract a scheduler relies on is
in apps/umbra/README.md, under "Running umbra on a farm", and the decision
in docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md, which
supersedes ADR 0042.

## Prior requests

- #601: "Render time limit" (implemented in #625, closed without merging)
