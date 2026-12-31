# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""umbra's exit statuses. This file owns how they decide what becomes of a task.

The problem. A task's umbra ends on some host of the farm, with nobody
watching. penumbra has to know what to do next: is the task done, is it
worth another try, or would another try fail the same way?

The solution. Every program ends with a number, its exit status. umbra
promises what each of its numbers means
(docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md).
penumbra reads the number alone, and not what umbra printed:

    status   umbra                             the task
    ──────   ───────────────────────────────   ─────────────────────────────
    0        rendered every frame              is completed
    75       was suspended: it wrote its       goes back into the queue, and
             checkpoint, to go on later        goes on from its checkpoint
    2        refused the command, a usage      fails, since another try would
             error                             fail the same way
    130      was cancelled by someone on       is cancelled
             its host
    1        failed                            goes back into the queue, up to
                                               ``retries`` times, then fails

The task of a denoise job runs ``umbra denoise``, whose statuses differ in one
place: it has no 130
(docs/adr/0100-umbra-denoise-denoises-the-frames-on-disk.md):

    status   umbra denoise                     the task
    ──────   ───────────────────────────────   ─────────────────────────────
    0        handled every frame               is completed
    75       was stopped: the frames it        goes back into the queue
             denoised keep their layer
    2        refused the command, a usage      fails
             error
    1        failed                            goes back into the queue, up to
                                               ``retries`` times, then fails

A denoise task that goes back into the queue runs the same command again,
which skips the frames that have the layer: so it goes on where the last
invocation stopped. With ``--overwrite``, it denoises every frame again.

The task of an encode job runs ``umbra encode``, whose statuses are those of
``umbra denoise``
(docs/adr/0099-a-movie-has-one-name-and-an-encode-runs-on-a-farm.md):

    status   umbra encode                      the task
    ──────   ───────────────────────────────   ─────────────────────────────
    0        wrote every movie                 is completed
    75       was stopped: the movies it        goes back into the queue
             wrote are complete
    2        refused the command, a usage      fails
             error, such as a movie that
             exists
    1        failed                            goes back into the queue, up to
                                               ``retries`` times, then fails

An encode task that goes back into the queue gives ``--overwrite``, and
encodes every movie again (penumbra.engine.farm).

A signal ended umbra if the status is 128 plus the signal's number. For
example, 137 is 128 + 9, and signal 9 is SIGKILL. Such a status, and any
other that the table lacks, counts as 1.

An agent may be told to stop while it still downloads umbra's image. No umbra
has run then, so there is no exit status. The agent reports 75 in its place,
since the task can go on later in the same way.

If someone stopped the task, every status but 0 leaves it stopped.
penumbra.engine.farm applies these rules.

penumbra's own commands exit with the same numbers. So a script reads
``penumbra render --wait`` as it reads ``umbra render``.
"""

SUCCESS = 0
FAILURE = 1
USAGE = 2
SUSPENDED = 75
CANCELLED = 130
