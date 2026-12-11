# The scheduler limits a run's time, through SIGTERM

This decision supersedes docs/adr/0042-a-time-limit-suspends-the-run.md.

ADR 0042 gave `umbra render` a budget of time, a farm's slot that ends or
a machine free overnight, after which the run suspended as on SIGTSTP. The
suspend was all it did: the checkpoint, the frames done, a suspended run's
exit status, and the same command resuming.

umbra already suspends that way on SIGTERM
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). How long a run may
take is the decision of whatever runs it: on a farm, the job scheduler,
which weighs the queue, priorities, preemption and the end of a slot, and
already holds the process; on a workstation, the user, for whom
`timeout --preserve-status -s TERM 8h umbra render …` does what the budget
did. A budget in umbra as well would be a second place that decides the
same thing, and the scheduler would have to pass its own limit to umbra's
command line. What umbra would add, a line naming the limit and a clock
that starts with the coordinator, is not worth a second source of truth.

## The decision

- **umbra has no time limit of its own.** A run's time is limited from
  outside, by SIGTERM or SIGTSTP, which suspend it.
- **The interface with a scheduler is the process's**, which
  `apps/umbra/README.md` documents under "Running umbra on a farm":
  - **SIGTERM suspends**: the coordinator hands out no more passes, folds
    what its render nodes rendered, writes the checkpoint and the frames
    done, and exits with 75. A scheduler requeues a job that exits with 75,
    and running the same command again resumes it.
  - **A grace period**: between SIGTERM and SIGKILL, the scheduler leaves
    the run the time to fold its render nodes' films and write the
    checkpoint. A run killed before then resumes from its last periodic
    checkpoint, at most 15 minutes old.
  - **The exit status says what to do next**: 0 completed; 75 suspended,
    to requeue; 1 failed, which may be retried; 2 a usage error, which a
    retry repeats; 130 cancelled.
  - **The figures**: each frame's `stats.<frame>.json` in the run
    directory says what the frame cost.

## Consequences

- `--time-limit` is not an option of `umbra render`; #601 is closed, and
  `.out-of-scope/render-time-limit.md` records why.
- A scheduler gives the grace period; umbra does not say how long a
  suspend will take. It is the time for each render node to finish the
  batch its devices render and send its films, for the coordinator to fold
  them, and for the checkpoint to be written.
- A run's end by its time and by the convergence of every pixel
  (docs/adr/0044-adaptive-sampling-decides-at-pass-boundaries.md) stay
  separate: the first is the scheduler's, the second umbra's.
