# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""penumbra, umbra's render farm manager.

A render farm runs ``umbra render --frames=a..b`` on many hosts, each over
frames of its own, in a run directory of its own. penumbra splits a job, a
scene and the options of ``umbra render`` that choose its frames, into
tasks of a few frames each, queues them first in, first out, and runs each
on a free host as a container of umbra's release image
(docs/adr/0054-penumbra-is-umbras-render-farm-manager.md). It runs nothing
but umbra, so it knows from umbra's contract what each exit status means,
how to stop a run without losing work and how to resume it
(docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md).

penumbra is released and versioned with umbra: __version__ is umbra's.
"""

__version__ = "0.1.0"
