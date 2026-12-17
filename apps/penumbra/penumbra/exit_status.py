# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""umbra's exit statuses, which penumbra reads and speaks
(docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md).

The engine decides a task's state by its invocation's exit status.
penumbra's own commands exit with the same statuses. A script then reads
``penumbra render --wait`` as it reads ``umbra render``. Each status says
how umbra's run ended:

- 0: completed;
- 1: failed, and a retry may succeed;
- 2: a usage error, and a retry fails the same way;
- 75: suspended to its checkpoint, and running it again resumes it;
- 130: cancelled.
"""

SUCCESS = 0
FAILURE = 1
USAGE = 2
SUSPENDED = 75
CANCELLED = 130
