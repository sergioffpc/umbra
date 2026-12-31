# The scheduler limits a run's time, through SIGTERM

Revised by docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md. A run
that `--to-pass` stops exits with 3. A suspend writes the images of the frame in
progress too, and a cancelled run can be resumed.

Revised by docs/adr/0093-a-suspend-does-not-wait-for-a-render-node-that-hangs.md.
A suspend waits at most 15 s for a render node that sends no part of its films,
then goes on without it.

Revised by docs/adr/0099-a-movie-has-one-name-and-an-encode-runs-on-a-farm.md. For `umbra encode`, exit status 75 means that SIGTERM or
SIGINT stopped it. The scheduler runs it again with `--overwrite`, which encodes
every movie again.

This decision supersedes docs/adr/0042-a-time-limit-suspends-the-run.md.

ADR 0042 gave `umbra render` a budget of time. The budget stood for a
farm's slot that ends, or a machine free overnight. Once it ran out, the
run suspended as on SIGTSTP. The suspend was all the budget did. It gave
the checkpoint, the frames done and a suspended run's exit status, and the
same command resumed the run.

umbra already suspends that way on SIGTERM
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). How long a run may
take is the decision of whatever runs it:

- On a farm, the job scheduler decides. It weighs the queue, priorities,
  preemption and the end of a slot, and it already holds the process.
- On a workstation, the user decides.
  `timeout --preserve-status -s TERM 8h umbra render …` does what the
  budget did.

A budget in umbra as well would be a second place that decides the same
thing. The scheduler would also have to pass its own limit to umbra's
command line. umbra would add only a line naming the limit and a clock that
starts with the coordinator. That is not worth a second source of truth.

## The decision

- **umbra has no time limit of its own.** A run's time is limited from
  outside, by SIGTERM or SIGTSTP, which suspend it.
- **The interface with a scheduler is the process's.**
  `apps/umbra/README.md` documents it under "Running umbra on a farm":
  - **SIGTERM suspends.** The coordinator hands out no more passes. It
    folds what its render nodes rendered, writes the checkpoint and the
    frames done, and exits with 75. A scheduler requeues a job that exits
    with 75. Running the same command again resumes it.
  - **A grace period.** The scheduler leaves time between SIGTERM and
    SIGKILL. In that time the run folds its render nodes' films and writes
    the checkpoint. A run killed before then resumes from its last periodic
    checkpoint, at most 15 minutes old.
  - **The exit status says what to do next.**
    - 0: completed.
    - 75: suspended, to requeue.
    - 1: failed, which may be retried.
    - 2: a usage error, which a retry repeats.
    - 130: cancelled.
  - **The figures.** Each frame's `stats.<frame>.json` in the run
    directory says what the frame cost.

## Consequences

- `--time-limit` is not an option of `umbra render`. #601 is closed, and
  `.out-of-scope/render-time-limit.md` records why.
- A scheduler gives the grace period. umbra does not say how long a
  suspend will take. A suspend takes the time for three steps:
  1. Each render node finishes the batch its devices render and sends its
     films.
  2. The coordinator folds them.
  3. The checkpoint is written.
- A run can end by its time or by the convergence of every pixel
  (docs/adr/0044-adaptive-sampling-decides-at-pass-boundaries.md). The two
  stay separate. The first is the scheduler's, the second umbra's.
