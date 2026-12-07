# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""penumbra's agent: on each host, takes tasks from the engine and runs each
invocation as a container of umbra's release image
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).

- ``podman``: the containers and images, through the podman command line;
- ``engine``: the agents' calls of the engine's API;
- ``agent``: what the agent does, one step at a time;
- ``command``: ``penumbra agent``.
"""
