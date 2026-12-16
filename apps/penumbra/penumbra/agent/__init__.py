# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""penumbra's agent runs on each host and takes tasks from the engine.

The agent runs each invocation as a container of umbra's release image
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md). The
package holds four modules:

- ``podman``: the containers and images, through the podman command line;
- ``engine``: the agents' calls of the engine's API;
- ``agent``: the agent's work, one step at a time;
- ``command``: ``penumbra agent``.
"""
