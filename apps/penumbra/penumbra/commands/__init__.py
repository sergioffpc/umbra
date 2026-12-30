# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The commands that a user types on their own machine
(docs/adr/0054-penumbra-is-umbras-render-farm-manager.md).

- ``render`` submits a job;
- ``status`` and ``log`` show what the farm does;
- ``stop`` stops a job or a task;
- ``farm`` shows the farm as a whole: its engine, its hosts and their
  devices;
- ``host`` shows the hosts, and takes one out of the farm and back;
- ``setup`` sets up the farm's engine on its machine;
- ``completion`` prints the script that completes the commands in bash.

All but ``completion`` call the engine through its public API
(penumbra.client). ``common`` holds what they share, and ``run_directory``
reads a task's run directory for ``render``.
"""
