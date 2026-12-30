# penumbra host add installs the agent over SSH, and the agent follows the engine

This decision revises
docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md. That record
rejected SSH as the way the engine drives a host. SSH now installs a host,
from the administrator's machine, and only that. The engine still never holds
a key, and never reaches a host. Once installed, an agent also moves to the
engine's version by itself.

The maintainer decided this on 2026-12-30, in the triage of #1590.

## Why

Joining a host to the farm took several steps by hand on each host:

- copy the farm token, and make a podman secret of it;
- enable `podman.socket`;
- write a `podman run` of nine options, whose mounts had to match
  `engine.toml`, and whose `--device` went only on a host with a GPU.

An upgrade of the farm then meant visiting every host again, to change the
version of its agent, since the engine refuses an agent of another version. A
host left behind took no work, and said so only in its log.

## The decision

- **`penumbra host add <destination>`** installs the agent. It runs on the
  administrator's machine, and reaches the host with the system's `ssh`, so
  with the administrator's keys and `~/.ssh/config`. `<destination>` is what
  `ssh` takes, such as `farm@render07`. penumbra stores no key.
- **The engine says what a host needs**, in a call of the public API,
  `GET /api/v1/farm/host`: the engine's version, the penumbra image of that
  version, the farm's mounts and the grace period. It takes the farm token,
  as every call does. The image is `ghcr.io/sergioffpc/penumbra:<version>`.
- **The command takes eight steps on the host**, one shell script each, and
  prints one line for each:
  1. podman is rootless, and of version 4.6 or later, the first whose Quadlet
     reads every key of the unit below;
  2. every mount of the farm is a directory, or the command names those that
     are not;
  3. the farm token becomes the podman secret `penumbra-token`. It goes on the
     SSH connection's stdin, never on a command line. The secret carries the
     token's SHA-256 as a label, so a second run sees whether it changed;
  4. `podman.socket` is enabled;
  5. the user lingers, so that systemd starts the user's services at boot.
     Where `loginctl` refuses, the command fails with
     `sudo loginctl enable-linger <user>`;
  6. the host pulls the penumbra image of the engine's version, and tags it
     `localhost/penumbra-agent:current`;
  7. a Quadlet unit, `~/.config/containers/systemd/penumbra-agent.container`,
     runs that tag with the options that `podman run` had. It gives the GPUs'
     CDI device only where `/etc/cdi/nvidia.yaml` exists. Its service starts
     again 10 s after any exit, with no limit on the starts, and at boot;
  8. systemd reloads its units and starts the agent. The command waits until
     the engine lists the host, online and of its version, or fails after
     120 s with the agent's log.

  A second run changes only what differs. The agent restarts only if the
  token, the image or the unit changed, or if it does not run.
- **The agent follows the engine's version.** The unit gives the agent the
  local tag with `--follow`. When the engine refuses the agent's version, the
  agent asks the engine what a host needs, and then:
  1. shuts down as on SIGTERM. It stops its invocation with the grace period,
     reports it, and says goodbye. umbra writes its checkpoint, and the task
     goes back into the queue with its job's umbra image, so another host
     resumes it;
  2. pulls the penumbra image of the engine's version, through the libpod
     API;
  3. moves the local tag to that image, through the libpod API alone, with
     no write to the host's files;
  4. exits with 0. systemd starts it again, and Quadlet runs the image that
     the tag names now.
- **The engine is the one source of the farm's version.** An agent moves to
  whatever version the engine is of, so it moves to an older version only when
  the engine is of it. An agent that cannot reach the engine stays as it is,
  and fences itself as before. The pull goes on beside the agent's steps, so
  SIGTERM still ends the agent. An agent whose pull or tag fails tries again a
  minute later, and takes no task meanwhile. An agent without `--follow`, or
  one refused for another reason than its version, stops its task, says
  goodbye, and ends with exit status 1.
- **An upgraded engine refuses the hosts of the engine before it.** The
  engine records each host's version as it introduces itself. After an
  upgrade, it refuses the heartbeats and the requests for a task of a host
  whose recorded version is not its own, with 409. The agent then introduces
  itself again, and the refusal of its version follows.
- **The agent gains one libpod call**: `POST /images/{name}/tag`, with the
  repository and the tag of the new name. The pull is the call that it makes
  for an umbra image.
- **The agent calls one public call of the engine,** the one of what a host
  needs. The agents' own calls are internal to a release, but an agent of one
  release calls an engine of another here. The public API is the part that
  outlives a release.
- **At run time nothing else changes.** The agent fences itself, and stops
  its task on SIGTERM, as ADR 0055 decides.
- **The manual steps stay**, for a host that SSH cannot reach. An agent
  started by them has no `--follow`, and is upgraded by hand.

## Considered options

- **No agent: the engine drives each host's podman over its REST API.** The
  engine would reach every host's podman over TCP. Rejected: fencing must be
  decided on the host, since a host cut off from the engine has to stop its
  own task. And the libpod API has no authentication: whoever reaches its
  port runs any container as the farm's user.
- **A `penumbra agent install` run by hand on each host.** It would make the
  same steps without SSH. Rejected: it still needs a visit to each host, and
  penumbra's command line installed on it.
- **SSH held by the engine.** The engine would install and upgrade the hosts
  itself. Rejected: the engine would hold a key to every host, as ADR 0055
  rejected. A compromised engine would then compromise the farm.
- **Upgrades by hand.** Each upgrade would run `penumbra host add` again on
  every host. Rejected: a host left behind takes no work until someone
  notices.
- **The unit names the image of a version, and the agent rewrites it.**
  Rejected: the agent would write into the host's files from its container,
  which then needs the user's systemd directory mounted. A local tag moves
  through the API it already speaks.
- **podman's auto-update, with a tag such as `latest` in the registry.**
  Rejected: the agent would follow the registry, not the engine, and an
  agent could run ahead of its engine.

## Consequences

- A host needs SSH from the administrator's machine once, at its install. The
  administrator's machine needs `ssh` and penumbra's command line.
- `--engine` of `penumbra host add` is also the address that the agent calls,
  so it names the engine as the host reaches it. The command refuses a
  loopback address.
- An upgrade of the farm is the engine's: the agents follow it within a few
  heartbeats. Each running task is suspended once, and resumes on another
  host or the same.
- The penumbra image of every version that an agent ran stays on the host,
  under its version's tag, until someone removes it.
- A farm whose hosts take the penumbra image from another registry than
  `ghcr.io` does not follow: the image's name is penumbra's own.
- A podman older than 4.6 is refused, where the agent itself works with
  podman 4.0 (docs/adr/0079-the-agent-drives-podman-through-its-rest-api.md).
  Such a host takes the manual steps.
- The public API gains `GET /api/v1/farm/host`, and its model `HostNeeds`.
