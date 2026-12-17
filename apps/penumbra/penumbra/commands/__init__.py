# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""penumbra's user commands, each a client of the engine's public API
(docs/adr/0054-penumbra-is-umbras-render-farm-manager.md).

The commands are render, status, log, stop and host. completion prints
their bash completion. ``common`` holds the helpers they share."""
