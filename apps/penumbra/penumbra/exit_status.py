# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""umbra's exit statuses, which penumbra reads and speaks
(docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md).

The engine decides a task's state by its invocation's exit status, and
penumbra's own commands exit with the same statuses, so that a script
reads ``penumbra render --wait`` as it reads ``umbra render``:

| Status | umbra's run |
| --- | --- |
| 0 | completed |
| 1 | failed: it may be retried |
| 2 | a usage error: a retry fails the same way |
| 75 | suspended to its checkpoint: running it again resumes it |
| 130 | cancelled |
"""

SUCCESS = 0
FAILURE = 1
USAGE = 2
SUSPENDED = 75
CANCELLED = 130
