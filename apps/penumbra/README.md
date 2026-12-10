# penumbra

umbra's render farm manager: it splits a scene's frames into tasks, queues
them, and runs each as a container of umbra's release image on the farm's
hosts. This package is its command line, and the engine and the agent that
the penumbra image runs. How to set up a farm and render on it follows; how
to use umbra itself is in [umbra's README](../umbra/README.md).

A **job** is a scene and the options of `umbra render` that choose its
frames and where they go; penumbra splits it into **tasks** of a few
consecutive frames each, and every task is one run of
`umbra render --frames=a..b` in a run directory of its own. The **engine**,
one per farm, holds the queue, first in, first out, by job then by frame.
An **agent** on every **host** asks it for work and runs each task, one
task per host at a time; each container it starts is an **invocation** of
the task. The command line, `penumbra`, submits and follows jobs from the
users' machines.

penumbra is released with umbra and has its version: the engine and the
agents run the `ghcr.io/sergioffpc/penumbra:X.Y.Z` image, and the command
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

- **Shared mounts**: the scenes and the run directories live on file
  systems that every host and every submitting machine mounts at the same
  paths, such as `/mnt/shots` and `/mnt/renders`. penumbra refuses a scene
  or a root outside them, and a host that lacks one takes no work.
- **The engine's machine**: podman, and a port, 8740, that every host and
  user reaches. Its database and the invocations' output live in a volume.
- **Each host**: Linux with podman, a user of its own for the farm, whose
  rootless podman runs the agent and the tasks, and, for its GPUs, the
  NVIDIA driver with its CDI specification
  (`sudo nvidia-ctk cdi generate --output=/etc/cdi/nvidia.yaml`).
- **Each submitting machine**: podman, which checks each job in umbra's
  image before it is queued, and Python 3.14 with pipx for the command
  line.
- **The farm token**, a secret that the engine, the agents and the users
  share. Without it the engine answers nothing.

The engine speaks plain HTTP: keep it on the farm's network, or put a proxy
with TLS in front of it.

## Making the farm token

Make it once, and copy it to every machine as a file that only its owner
can read; penumbra refuses one that others can read:

```sh
mkdir -p ~/.config/penumbra
(umask 077 && openssl rand -hex 32 >~/.config/penumbra/token)
```

The command line reads it from `PENUMBRA_TOKEN`, or the file
`PENUMBRA_TOKEN_FILE` names, or `~/.config/penumbra/token`. The engine and
the agents, which run as containers, take it as a podman secret:

```sh
podman secret create penumbra-token ~/.config/penumbra/token
```

## Starting the engine

The engine reads `/etc/penumbra/engine.toml`, where every key has a
default; a farm sets at least its image and its mounts:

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

L must be longer than F, H and the grace period together, so that a host cut
off from the engine has stopped writing before its task runs elsewhere, and
F longer than H: the engine refuses a configuration where either is not.
Then:

```sh
podman run -d --name penumbra-engine --restart=always -p 8740:8740 \
  -v penumbra:/var/lib/penumbra \
  -v "$PWD/engine.toml:/etc/penumbra/engine.toml:ro" \
  --secret penumbra-token,type=env,target=PENUMBRA_TOKEN \
  ghcr.io/sergioffpc/penumbra:X.Y.Z engine
```

Upgrading the farm's image, by changing `image` and restarting the engine,
takes effect for the jobs rendered after it: each job keeps the digest it
was rendered with, its resumes included.

## Starting an agent on each host

As the farm's user on the host, start its podman socket, then the agent,
which reaches the engine and the socket, sees the farm's mounts and the
GPUs, and introduces the host under its name:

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
container's root to the farm's user, so the files the tasks write on the
mounts are that user's. The agent and the engine must be of one version:
the engine refuses an agent of another, naming both. On `podman stop
penumbra-agent`, give it the grace period (`-t 300`): the agent stops its
task, which suspends to its checkpoint, and the task is queued again.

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
frames and where they go, `--frames`, `--step`, `--settings` and
`--root`, and:

- refuses a scene or a root outside the farm's mounts;
- resolves the farm's image, or `--image`, to its digest, and runs
  `umbra render --dry-run` in it (see
  [Checking a render without rendering it](../umbra/README.md#checking-a-render-without-rendering-it)):
  a scene, settings or frames that umbra refuses refuse the job, with
  umbra's message, and so does an image whose umbra prints that line in
  another `schema` than this penumbra reads;
- splits the frames into tasks of `--chunk` frames, 1 by default, named
  as umbra names their run directories, `1-8`, `9-16`, …, or `1-15x2`
  with a step;
- reads each task's run directory: a task with no checkpoint and a
  `stats.<frame>.json` for each of its frames completed already and is not
  queued; one with a checkpoint resumes; one missing or empty starts; one
  holding anything else refuses the job, naming each such directory, to
  be removed;
- queues the rest, and prints the job's id.

The engine refuses a job whose run directories belong to a job still in
the queue. `--name` names the job, `<scene>/<settings>` by default. With
`--wait`, `penumbra render` waits for the job and exits as `umbra render`
would: 0 when every task completed, 75 when it was stopped, 1 when a task
failed, 2 when the job was refused.

A host runs each task, and its exit status decides what comes next:

| umbra's exit status | The task |
| --- | --- |
| 0 | completed |
| 75 | suspended: queued again, first of its job |
| 1, or a signal | queued again, up to `retries` times, then failed |
| 2 | failed: a usage error, which a retry repeats |
| 130 | cancelled, by someone on its host |

A host that sends no heartbeat for L seconds loses its task, which is
queued again. A host that cannot pull a job's image or start its container
K times in a row is quarantined, and takes no work until it is enabled.

## Following a job

```sh
penumbra status            # the jobs: their state, tasks done and failed
penumbra status 12         # the tasks of job 12, their host and attempts
penumbra log 12            # the invocations of job 12
penumbra log 12/1-8        # each invocation of task 1-8, and its output
penumbra log -f 12         # job 12's output as it comes; every job without one
```

`penumbra log -f` prefixes each line with its job, task and host, one
color per job, and the engine's events, a task done, retried or lost, with
`penumbra`; `--no-color`, `NO_COLOR` or output that is not a terminal
leaves the colors out. The engine forgets a finished job, with its
output, after the retention period; the run directories stay.

## Stopping and resuming a job

```sh
penumbra stop 12           # every task of job 12
penumbra stop 12/1-8       # one task
```

Each running task receives SIGTERM, writes its checkpoint and exits with
75; the others leave the queue. Nothing is deleted: rendering the job again
with the same options and `--chunk` resumes it where it stopped, as its run
directories decide, and leaves out the tasks that completed.

## Taking a host out

```sh
penumbra host                  # the hosts, their state, task and resources
penumbra host disable gpu07    # takes no more tasks; the one it runs finishes
penumbra host enable gpu07     # back in the farm, out of quarantine too
```

## Scripting the farm: the HTTP API

Everything the command line does to the engine, a script can do through
its public HTTP API, which the command line itself uses. The engine
describes it at `http://engine.example:8740/openapi.json`, an OpenAPI
document, and shows it as a page at `/docs`; both are served without the
farm token. Every call under `/api/v1` needs it, as a bearer token:

```sh
export PENUMBRA_ENGINE=http://engine.example:8740
TOKEN=$(cat ~/.config/penumbra/token)
api() { curl -sS -H "Authorization: Bearer ${TOKEN}" "$@"; }
api "${PENUMBRA_ENGINE}/api/v1/farm"
# {"version":"X.Y.Z","image":"ghcr.io/sergioffpc/umbra:X.Y.Z","mounts":["/mnt/renders","/mnt/shots"]}
```

**What a client checks before it renders a job.** The engine takes a job
already resolved and never checks it against the files: that is what
`penumbra render` does before it submits, and a script that submits must do
it too. A job that skips it queues tasks that fail at once with umbra's
usage error, exit status 2.

1. The scene and the root are absolute and inside the farm's `mounts`.
2. The image is pinned by digest, `<repository>@sha256:<digest>`: the
   farm's `image`, or another, pulled and resolved, such as with
   `podman image inspect --format '{{index .RepoDigests 0}}'`.
3. `umbra render --dry-run` in that image, with the farm's mounts at the
   same paths, accepts the scene, settings and frames, and prints its run
   directories' parent and time codes (see
   [Checking a render without rendering it](../umbra/README.md#checking-a-render-without-rendering-it)).
4. The time codes are split into tasks of consecutive frames, each named
   as umbra names its run directory, `<a>-<b>` or `<a>-<b>x<step>`, its
   `directory` that parent joined with its name.
5. Each task's run directory is read as `penumbra render` reads it (see
   [Rendering a job](#rendering-a-job)): a task that completed is left out,
   one that resumes or starts is submitted, and one whose run directory
   holds anything else is not rendered until it is removed.

**Render a resolved job.** The engine answers 201 with the job, its `id`
among it:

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
`stopped`; a task's also `cancelled`. `/output` streams one JSON object per
line from the moment of the call, until the client closes it: an
invocation's line, `"kind": "output"`, with its `job`, `task`, `host` and
`invocation`, or an event of the engine's, `"kind": "event"`. Without
`job`, it streams the whole farm; `job` may be given more than once.

**Stop it, or one task**, which suspends what runs and takes the rest out
of the queue:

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

**Errors.** Every error is one JSON shape, whose message a person can
read, as the command line prints it:
`{"error": {"status": 409, "message": "job 12 is completed: nothing to stop"}}`.

| Status | Means |
| --- | --- |
| 401 | the farm token is missing, or is not the farm's |
| 404 | no such job, task, invocation or host |
| 409 | the farm's state refuses it: a job whose run directories belong to a job still in the queue, a job or task with nothing to stop, a host disabled or enabled already |
| 422 | the request breaks the API's models: a field missing, unknown or out of range, or two tasks of a job with one name or one run directory |
