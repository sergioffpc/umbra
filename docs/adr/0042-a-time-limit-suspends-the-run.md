# A time limit suspends the run

This decision is superseded by
docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md: umbra
has no time limit of its own, and a scheduler limits a run's time by
SIGTERM, which suspends it.

It was decided and never built.

A render can be given a budget of time: a farm's slot that ends, a machine
that is free overnight. Arnold's `max_render_seconds` ends a render when the
budget runs out and writes what it has. umbra's sample passes
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md) make any
pass boundary a valid image, so stopping there loses nothing that was
rendered.

What stopping means is already decided. Since
docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md, every
run writes its checkpoint, and a run directory that holds frames and no
checkpoint is refused. A time limit that wrote the frames and no checkpoint
would leave a directory the next run refuses, and work that cannot be
continued. So a time limit does what a suspend does.

## The decision

- **A time limit is a budget for the run**, measured on the coordinator's
  clock from the start of the run, not from the start of each frame.
- **When the budget runs out, the run suspends**, as on SIGTSTP
  (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md): the coordinator
  hands out no more passes, folds what its render nodes have rendered,
  writes the checkpoint and the frames as far as their passes go, and ends
  with the exit status of a suspended run.
- **Running the same command again resumes**, as for any run directory that
  holds a checkpoint (ADR 0039), with a budget of its own. A frame can thus
  be rendered over several budgets, and a run is complete when its last
  frame has all its passes, whatever the number of budgets it took.
- **The run says why it stopped**: the line that reports the suspend names
  the time limit and how long the run rendered.
- A run that completes within its budget ends as any run does.

How the budget is given, an option of `umbra render` or an attribute of the
render settings, and its name, are the issue's to settle (#601).

## Consequences

- No new state: the time limit reuses the suspend's path, so the checkpoint,
  the fold of the partial films and the resume need nothing new.
- A frame written when the budget ran out holds fewer samples than it asks
  for, as a suspended run's frames do; only the resumed run completes it.
- A budget per frame, which would end a frame early and go on to the next
  with fewer samples, is not decided here: it changes what a completed
  frame is, and is related to the stop rules of adaptive sampling (#233).
- The budget counts wall time on the coordinator; time a render node spends
  joining or leaving counts, and the time to write the checkpoint and the
  frames after the budget runs out is added to it.
