# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""penumbra, umbra's render farm manager.

A render farm runs ``umbra render --frames=a..b`` on many hosts. Each host
renders frames of its own, in a run directory of its own
(docs/adr/0054-penumbra-is-umbras-render-farm-manager.md):

1. A user submits a job: a scene and the options of ``umbra render`` that
   choose its frames.
2. penumbra splits the job into tasks of a few frames each.
3. penumbra queues the tasks first in, first out.
4. penumbra runs each task on a free host, as a container of umbra's
   release image.

penumbra runs nothing but umbra. umbra's contract tells it what each exit
status means, how to stop a run without losing work, and how to resume it
(docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md).

penumbra is released and versioned with umbra: __version__ is umbra's.
__commit__ is the commit penumbra is built from, in full, as umbra names
its own (include/umbra/base/core/build.h). The release's wheel records it
(forge/penumbra.py). It is "unknown" in the source tree, as umbra's is
outside a git checkout. A job's image must hold umbra of the same version
and commit.
"""

__version__ = "0.6.0"
__commit__ = "unknown"
