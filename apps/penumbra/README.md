# penumbra

penumbra is umbra's render farm manager. It splits a scene's frames into
tasks and queues them. It runs each task as a container of umbra's release
image on the farm's hosts. This package holds penumbra's command line, and
the engine and the agent that the penumbra image runs. This manual explains
how to set up a farm and render on it.
[umbra's README](../umbra/README.md) explains how to use umbra itself.

A **job** is a scene and the options of `umbra render` that choose its
frames and where they go. penumbra splits a job into **tasks** of a few
consecutive frames each. Every task is one run of
`umbra render --frames=a..b`, in a run directory of its own. The
**engine**, one per farm, holds the queue: first in, first out, by job
then by frame. An **agent** on every **host** asks the engine for work and
runs each task, one task per host at a time. Each container the agent
starts is an **invocation** of the task. The command line, `penumbra`,
submits and follows jobs from the users' machines.

penumbra is released with umbra and has umbra's version. The engine and
the agents run the `ghcr.io/sergioffpc/penumbra:X.Y.Z` image. The command
line is a wheel among the assets of umbra's GitHub Release.

## Contents

- [What a farm needs](#what-a-farm-needs)
- [Making the farm token](#making-the-farm-token)
- [Starting the engine](#starting-the-engine)
- [Starting an agent on each host](#starting-an-agent-on-each-host)
- [Installing the command line](#installing-the-command-line)
- [Rendering a job](#rendering-a-job)
- [Following a job](#following-a-job)
- [Stopping and resuming a job](#stopping-and-resuming-a-job)
- [Taking a host out](#taking-a-host-out)
- [Scripting the farm: the HTTP API](#scripting-the-farm-the-http-api)

## What a farm needs

- **Shared mounts**: the scenes and the run directories live on shared
  file systems, such as `/mnt/shots` and `/mnt/renders`. Every host and
  every submitting machine mounts them at the same paths. penumbra refuses
  a scene or a root outside them. A host that lacks one of them takes no work.
- **The engine's machine**: podman, and a port, 8740, that every host and
  user reaches. A volume holds the engine's database and the invocations'
  output.
- **Each host**: Linux with podman, and a user of its own for the farm.
  That user's rootless podman runs the agent and the tasks. A host with
  GPUs also needs the NVIDIA driver with its CDI specification
  (`sudo nvidia-ctk cdi generate --output=/etc/cdi/nvidia.yaml`).
- **Each submitting machine**: podman, which checks each job in umbra's
  image before the job is queued, and Python 3.14 with pipx for the command
  line.
- **The farm token**: a secret that the engine, the agents and the users
  share. Without it, the engine answers nothing.

The engine speaks plain HTTP. Keep it on the farm's network, or put a proxy
with TLS in front of it.

## Making the farm token

Make the farm token once. Copy it to every machine as a file that only its
owner can read. penumbra refuses a token file that others can read:

```sh
mkdir -p ~/.config/penumbra
(umask 077 && openssl rand -hex 32 >~/.config/penumbra/token)
```

The command line reads the token from `PENUMBRA_TOKEN`, then from the file
that `PENUMBRA_TOKEN_FILE` names, then from `~/.config/penumbra/token`. The
engine and the agents run as containers, and take the token as a podman
secret:

```sh
podman secret create penumbra-token ~/.config/penumbra/token
```

## Starting the engine

The engine reads `/etc/penumbra/engine.toml`, where every key has a
default. A farm sets at least its image and its mounts:

```toml
image = "ghcr.io/sergioffpc/umbra:X.Y.Z"   # the farm's current umbra image
mounts = ["/mnt/renders", "/mnt/shots"]    # the farm's shared mounts
# database = "sqlite:////var/lib/penumbra/penumbra.db"   # or PostgreSQL
# data = "/var/lib/penumbra"   # the directory of the invocations' output
# listen = "0.0.0.0:8740"
# grace = 300        # seconds between SIGTERM and SIGKILL of a stopped task
# heartbeat = 10     # H: seconds between two heartbeats of an agent
# fence = 60         # F: an agent cut off this long stops its task
# loss = 420         # L: a host silent this long loses its task
# retries = 2        # retries of a task that failed with 1 or a signal
# quarantine = 3     # K: faults of a host in a row that take it out
# retention = 604800 # seconds a finished job is kept: 7 days
```

The engine checks two orders between these times, and refuses a
configuration that breaks either:

- L is longer than F, H and the grace period together. A host cut off from
  the engine thus stops writing before its task runs elsewhere.
- F is longer than H.

Then start the engine:

```sh
podman run -d --name penumbra-engine --restart=always -p 8740:8740 \
  -v penumbra:/var/lib/penumbra \
  -v "$PWD/engine.toml:/etc/penumbra/engine.toml:ro" \
  --secret penumbra-token,type=env,target=PENUMBRA_TOKEN \
  ghcr.io/sergioffpc/penumbra:X.Y.Z engine
```

To upgrade the farm's image, change `image` and restart the engine. The new
image renders the jobs submitted after the restart. Each job keeps the
digest it was submitted with, its resumes included.

## Starting an agent on each host

As the farm's user on the host, start the user's podman socket, then the
agent. The agent reaches the engine and the socket, and sees the farm's
mounts and the GPUs. It speaks podman's REST API over the socket, so the
tasks' containers run in the user's podman. It introduces the host to the
engine under the host's name:

```sh
systemctl --user enable --now podman.socket
podman run -d --name penumbra-agent --restart=always --network=host \
  --user=0:0 --hostname="$(hostname)" \
  -v "$XDG_RUNTIME_DIR/podman/podman.sock:/run/podman/podman.sock" \
  -v /mnt/renders:/mnt/renders -v /mnt/shots:/mnt/shots \
  --device nvidia.com/gpu=all \
  --secret penumbra-token,type=env,target=PENUMBRA_TOKEN \
  ghcr.io/sergioffpc/penumbra:X.Y.Z \
  agent --engine=http://engine.example:8740 \
  --podman=unix:///run/podman/podman.sock
```

Leave out `--device` on a host without a GPU. Rootless podman maps the
container's root to the farm's user. The files the tasks write on the
mounts are thus that user's. The agent and the engine must be of one
version. The engine refuses an agent of another version, naming both.

Give `podman stop penumbra-agent` the grace period (`-t 300`). The agent
then stops its task, the task suspends to its checkpoint, and the engine
queues the task again.

## Installing the command line

```sh
pipx install https://github.com/sergioffpc/umbra/releases/download/vX.Y.Z/penumbra-X.Y.Z-py3-none-any.whl
export PENUMBRA_ENGINE=http://engine.example:8740
mkdir -p ~/.local/share/bash-completion/completions
penumbra completion bash >~/.local/share/bash-completion/completions/penumbra
```

## Rendering a job

```sh
penumbra render /mnt/shots/shot010.usda --frames=1..240 --chunk=8 \
  --root=/mnt/renders
```

`penumbra render` takes the options of `umbra render` that choose the
frames and where they go: `--frames`, `--step`, `--render-settings` and
`--root`.
It then takes these steps:

1. It refuses a scene or a root outside the farm's mounts.
2. It resolves the farm's image, or `--image`, to its digest, and pulls it.
3. It runs `umbra render --dry-run` in that image (see
   [Checking a render without rendering it](../umbra/README.md#checking-a-render-without-rendering-it)).
   When umbra refuses the scene, settings or frames, penumbra refuses the
   job, with umbra's message. penumbra also refuses an image whose umbra is
   of another build than penumbra's: another version, or another commit.
   The job's image must hold penumbra's own release.
4. It splits the frames into tasks of `--chunk` frames, 1 by default. Each
   task is named as umbra names its run directory: `1-8`, `9-16`, …, or
   `1-15x2` with a step.
5. It reads each task's run directory, as the table below shows.
6. It queues the remaining tasks, and prints the job's id.

| The run directory | The task |
| --- | --- |
| has no checkpoint, and a `stats.<frame>.json` for each of the task's frames | completed already: not queued |
| has a checkpoint | resumes |
| is missing or empty | starts |
| holds anything else | refuses the job |

A refused job names each such run directory, to be removed.

The engine refuses a job whose run directories belong to a job still in
the queue. `--name` names the job, `<scene>/<settings>` by default. With
`--wait`, `penumbra render` waits for the job and exits as `umbra render`
would:

- 0 when every task completed;
- 75 when the job was stopped;
- 1 when a task failed;
- 2 when the job was refused.

A host runs each task. The task's exit status decides what comes next:

| umbra's exit status | The task |
| --- | --- |
| 0 | completed |
| 75 | suspended: queued again, first of its job |
| 1, or a signal | queued again, up to `retries` times, then failed |
| 2 | failed: a usage error, which a retry repeats |
| 130 | cancelled, by someone on its host |

A host that sends no heartbeat for L seconds loses its task. The engine
queues that task again, first of its job. A host may fail K times in a row
to pull a job's image or to start its container. The engine then
quarantines the host, which takes no work until someone enables it.

## Following a job

```sh
penumbra status            # the jobs: their state, tasks done and failed
penumbra status 12         # the tasks of job 12, their host and attempts
penumbra log 12            # the invocations of job 12
penumbra log 12/1-8        # each invocation of task 1-8, and its output
penumbra log -f 12         # job 12's output as it comes; every job without one
```

`penumbra log -f` prefixes each line with its job, task and host, in one
color per job. It prefixes the engine's events, such as a task done,
retried or lost, with `penumbra`. `--no-color`, `NO_COLOR` or output that
is not a terminal leaves the colors out. The engine forgets a finished job
and its output after the retention period. The run directories stay.

## Stopping and resuming a job

```sh
penumbra stop 12           # every task of job 12
penumbra stop 12/1-8       # one task
```

Each running task receives SIGTERM, writes its checkpoint and exits
with 75. The stopped tasks that wait in the queue leave it. penumbra deletes
nothing. To resume the job, render it again with the same options and
`--chunk`. The run directories decide where each task resumes, and the
tasks that completed are left out.

## Taking a host out

```sh
penumbra host                  # the hosts, their state, task and resources
penumbra host disable gpu07    # takes no more tasks; the one it runs finishes
penumbra host enable gpu07     # back in the farm, out of quarantine too
```

## Scripting the farm: the HTTP API

A script can do everything the command line does to the engine, through
the engine's public HTTP API. The command line itself uses this API. The
engine describes the API in an OpenAPI document, at
`http://engine.example:8740/openapi.json`. It also shows the API as a page
at `/docs`. The engine serves both without the farm token. Every call under
`/api/v1` needs the token, as a bearer token:

```sh
export PENUMBRA_ENGINE=http://engine.example:8740
TOKEN=$(cat ~/.config/penumbra/token)
api() { curl -sS -H "Authorization: Bearer ${TOKEN}" "$@"; }
api "${PENUMBRA_ENGINE}/api/v1/farm"
# {"version":"X.Y.Z","image":"ghcr.io/sergioffpc/umbra:X.Y.Z","mounts":["/mnt/renders","/mnt/shots"]}
```

**What a client checks before it renders a job.** The engine takes a job
already resolved, and never checks it against the files. `penumbra render`
makes these checks before it submits, and a script that submits must make
them too. A job that skips them queues tasks that fail at once. Each fails
with umbra's usage error, exit status 2.

1. The scene and the root are absolute and inside the farm's `mounts`.
2. The image is pinned by digest: `<repository>@sha256:<digest>`. It is the
   farm's `image`, or another image, pulled and resolved, such as with
   `podman image inspect --format '{{index .RepoDigests 0}}'`.
3. `umbra render --dry-run` runs in that image, with the farm's mounts at
   the same paths. It accepts the scene, settings and frames. It prints the
   parent of the run directories, and the time codes (see
   [Checking a render without rendering it](../umbra/README.md#checking-a-render-without-rendering-it)).
4. The time codes are split into tasks of consecutive frames. Each task is
   named as umbra names its run directory: `<a>-<b>` or `<a>-<b>x<step>`.
   A task's `directory` is that parent joined with the task's name.
5. Each task's run directory is read as `penumbra render` reads it (see
   [Rendering a job](#rendering-a-job)). A task that completed is left out.
   A task that resumes or starts is submitted. A task whose run directory
   holds anything else does not render until its run directory is removed.

**Render a resolved job.** The engine answers 201 with the job, which holds
its `id`:

```sh
api -X POST -H 'Content-Type: application/json' \
  "${PENUMBRA_ENGINE}/api/v1/jobs" -d @- <<'JSON'
{
  "name": "shot010/final",
  "user": "ana",
  "scene": "/mnt/shots/shot010.usda",
  "settings": null,
  "root": "/mnt/renders",
  "image": "ghcr.io/sergioffpc/umbra@sha256:…",
  "tasks": [
    {"name": "1-8", "first": 1, "last": 8, "step": 1,
     "directory": "/mnt/renders/shot010/final/1-8"},
    {"name": "9-16", "first": 9, "last": 16, "step": 1,
     "directory": "/mnt/renders/shot010/final/9-16"}
  ]
}
JSON
```

**Follow its status and its output:**

```sh
api "${PENUMBRA_ENGINE}/api/v1/jobs"                  # every job
api "${PENUMBRA_ENGINE}/api/v1/jobs/12"               # job 12 with its tasks
api "${PENUMBRA_ENGINE}/api/v1/jobs/12/tasks/1-8"     # one task
api "${PENUMBRA_ENGINE}/api/v1/jobs/12/invocations"   # its invocations
api "${PENUMBRA_ENGINE}/api/v1/invocations/31/output" # one's output, as text
api -N "${PENUMBRA_ENGINE}/api/v1/output?job=12"      # its output as it comes
```

A job's `state` is `queued`, `running`, `completed`, `failed` or
`stopped`. A task's `state` may also be `cancelled`. `/output` streams one
JSON object per line, from the moment of the call until the client closes
it. Each object is one of these:

- a line of an invocation, `"kind": "output"`, with its `job`, `task`,
  `host` and `invocation`;
- an event of the engine, `"kind": "event"`.

Without `job`, `/output` streams the whole farm. `job` may be given more
than once.

**Stop it, or one task.** A stop suspends the tasks that run, and takes the
rest out of the queue:

```sh
api -X POST "${PENUMBRA_ENGINE}/api/v1/jobs/12/stop"
api -X POST "${PENUMBRA_ENGINE}/api/v1/jobs/12/tasks/1-8/stop"
```

**Take a host out, and back:**

```sh
api "${PENUMBRA_ENGINE}/api/v1/hosts"
api -X POST "${PENUMBRA_ENGINE}/api/v1/hosts/gpu07/disable"
api -X POST "${PENUMBRA_ENGINE}/api/v1/hosts/gpu07/enable"
```

**Errors.** Every error has one JSON shape, with a message a person can
read. The command line prints that message:
`{"error": {"status": 409, "message": "job 12 is completed: nothing to stop"}}`.

| Status | Means |
| --- | --- |
| 401 | the farm token is missing, or is not the farm's |
| 404 | no such job, task, invocation or host |
| 409 | the farm's state refuses the request: a job whose run directories belong to a job still in the queue, a job or task with nothing to stop, or a host disabled or enabled already |
| 422 | the request breaks the API's models: a field missing, unknown or out of range, or two tasks of a job with one name or one run directory |
