# A render time limit

`umbra render` has no option or attribute that gives a run a budget of
time, such as Arnold's `max_render_seconds`. SIGTERM limits a run's time
from outside, and suspends the run.

## Why this is out of scope

What runs a render decides how long the render may take. On a farm, that
is the job scheduler. The scheduler weighs the queue, priorities,
preemption and the end of a slot, and it holds the process. On a
workstation, it is the user. Both can end a render with SIGTERM. umbra
answers SIGTERM with everything a time limit would do:

1. It hands out no more samples.
2. It folds what its render nodes rendered.
3. It writes the checkpoint and the frames done.
4. It exits with 75.

The same command then resumes the run:

```sh
timeout --preserve-status -s TERM -k 10m 8h umbra render scene.usda   # exit 75
umbra render scene.usda                                               # the rest
```

A budget inside umbra would be a second place that decides the same thing.
The scheduler would have to keep it in step with its own. umbra would add
only a line that names the limit and a clock that starts with the
coordinator node. That is not worth the cost. The contract a scheduler
relies on is in apps/umbra/README.md, under "Running umbra on a farm".
The decision is
docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md, which
supersedes ADR 0042.

## Prior requests

- #601: "Render time limit" (implemented in #625, closed without merging)
