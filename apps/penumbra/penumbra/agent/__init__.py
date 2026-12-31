# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""penumbra's agent, the program that runs on each host of the farm.

The agent asks the engine for tasks, and runs each one as a container of
umbra's release image
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md). A container
is a program that runs with files of its own, taken from an image, so the
host needs no umbra installed. podman is the tool that runs containers.

The package holds four modules:

- ``agent``: what the agent does, one step at a time. Start there;
- ``podman``: the containers and images of the host, through podman's REST
  API;
- ``engine``: the calls that an agent makes to the engine;
- ``command``: ``penumbra agent``, the command that runs the agent.
"""
