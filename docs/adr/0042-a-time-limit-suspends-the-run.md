# A time limit suspends the run

This decision is superseded by
docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md. Under
it, umbra has no time limit of its own. A scheduler limits a run's time by
SIGTERM, which suspends the run.

It was decided and never built.

A render can be given a budget of time, such as a farm's slot that ends, or
a machine that is free overnight. Arnold's `max_render_seconds` ends a
render when the budget runs out, and writes what it has. umbra renders in
sample passes
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). They
make any pass boundary a valid image. So stopping there loses nothing
that was rendered.

What stopping means is already decided. Since
docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md, every
run writes its checkpoint. A run directory that holds frames and no
checkpoint is refused. Suppose a time limit wrote the frames and no
checkpoint. It would leave a directory that the next run refuses, and work
that cannot be continued. So a time limit does what a suspend does.

## The decision

- **A time limit is a budget for the run.** The coordinator's clock
  measures it from the start of the run, not from the start of each frame.
- **When the budget runs out, the run suspends**, as on SIGTSTP
  (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). The coordinator:
  1. hands out no more passes;
  2. folds what its render nodes have rendered;
  3. writes the checkpoint, and the frames as far as their passes go;
  4. ends with the exit status of a suspended run.
- **Running the same command again resumes**, as for any run directory that
  holds a checkpoint (ADR 0039). The resumed run has a budget of its own. A
  frame can thus be rendered over several budgets. A run is complete when
  its last frame has all its passes, whatever the number of budgets it
  took.
- **The run says why it stopped.** The line that reports the suspend names
  the time limit and how long the run rendered.
- A run that completes within its budget ends as any run does.

The issue settles how the budget is given, and its name (#601). It may be
an option of `umbra render` or an attribute of the render settings.

## Consequences

- No new state. The time limit reuses the suspend's path. So the
  checkpoint, the fold of the partial films and the resume need nothing
  new.
- A frame written when the budget ran out holds fewer samples than it asks
  for, as a suspended run's frames do. Only the resumed run completes it.
- A budget per frame is not decided here. It would end a frame early and go
  on to the next with fewer samples. It changes what a completed frame is.
  It is related to the stop rules of adaptive sampling (#233).
- The budget counts wall time on the coordinator. The time a render node
  spends joining or leaving counts. The time to write the checkpoint and
  the frames after the budget runs out is added to it.
