# Hosts run umbra in containers an agent starts

This decision revises docs/adr/0005-releases-are-a-chiseled-image.md: a
release also carries the `penumbra` image and the wheel of penumbra's
command line.

penumbra hands tasks to the farm's hosts
(docs/adr/0054-penumbra-is-umbras-render-farm-manager.md). On each host,
something has to start `umbra render`, send it SIGTERM and wait out its
grace period, read its exit status, and keep its output. Every host must
run the same build for the whole of a job, since a run resumes only on the
build that suspended it (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md).
And a host that the engine can no longer reach must not go on writing into
a run directory that another host has taken over: umbra does not lock its
run directory.

## The decision

- **The engine**, `penumbra engine`, is one daemon that holds the queue,
  the hosts and the history of every invocation. Its state is in an SQL
  database through SQLAlchemy Core, with its schema migrated by Alembic: a
  file of SQLite by default, or any database SQLAlchemy reaches, such as
  PostgreSQL or MySQL, by its URL. Only the engine connects to it. The
  engine serves a JSON API over HTTP with FastAPI, whose Pydantic models
  are the contract with the agents, the command line and any other client.
  The part the command line uses is public, documented by the OpenAPI
  description the engine serves
  (docs/adr/0054-penumbra-is-umbras-render-farm-manager.md); the agents'
  part is internal to a release, since an engine and its agents are of one
  version. It keeps each
  invocation's output in a file of its own, not in the database, and
  forgets a finished job, with its output, after a retention period.
- **The agent**, `penumbra agent`, runs on every host, as a container
  itself, with the rootless podman socket of a user of its own. It
  introduces itself to the engine when it starts, so a host joins the farm
  by starting its agent. It asks the engine for work over HTTP, and sends
  a heartbeat with the output of its invocation. The engine never
  connects to a host: what it wants of an agent, such as stopping a task,
  comes back in the answer to a heartbeat.
- **Each invocation is a container** of umbra's release image
  (docs/adr/0005-releases-are-a-chiseled-image.md), started by the agent
  with the host's GPUs, the host network, and the farm's shared mounts at
  the same paths. The engine's configuration lists those mounts. An agent
  on a host that lacks one takes no work, and says why. The agent waits
  for the container's exit status, sends it to the engine, and removes the
  container once the engine has acknowledged it. Images stay cached on the
  host, and the agent removes the digests no active job uses.
- **A job pins its image by digest.** When a job is rendered, the command
  line resolves the farm's current image, or the one `--image` names, to
  its digest, and the job keeps it: each of its invocations runs that
  digest, its resumes included, whatever the farm's current image becomes.
- **The exit status alone decides** what happens to a task:

  | Status | The task |
  | --- | --- |
  | 0 | completed |
  | 75 | suspended: queued again, first of its job, unless it was stopped |
  | 1, or a death by a signal | failed: queued again, up to 2 retries, then failed |
  | 2 | failed, without a retry |
  | 130 | cancelled, by someone on the host: not queued again |

  A task that fails leaves the rest of its job running.
- **An agent fences itself.** An agent that cannot reach the engine for F
  seconds suspends its invocation, with SIGTERM and then SIGKILL after the
  grace period, and starts nothing until it reaches the engine again. The
  engine takes a task as lost, and queues it again first of its job, only
  after L seconds without a heartbeat, with L longer than F and the grace
  period together. So by the time another host takes the task, the first
  has stopped writing to its run directory. A lost task does not count as
  a retry.
- **A failing host is quarantined.** A host whose invocations fail K times
  in a row for reasons of its own, an image it cannot pull or a container
  it cannot start, takes no work until `penumbra host enable` puts it
  back. A broken host does not use up the retries of the queue.
- **One farm token**, from `PENUMBRA_TOKEN` or a file only its owner can
  read, is held by the engine, the agents and the command line. The engine
  answers nothing without it. Who rendered a job is the submitter's
  `$USER`, shown and never trusted. The engine speaks plain HTTP. TLS is
  a proxy's in front of it.
- **One image, `penumbra`, holds the engine and the agent**, tagged as
  umbra's release is. An engine refuses an agent of another version,
  naming both. The command line is a wheel among the release's assets,
  installed with pipx on the submitting machines.

## Considered options

- **No agent: the engine starts each container over SSH.** Rejected: a
  host would need no agent, but SIGTERM and the grace period would cross
  a connection that may drop. The engine would hold a key to every host,
  and only the absence of a connection would say a host is gone.
- **An agent installed on the host.** Rejected: a container of its own is
  installed, upgraded and removed as one image, with the same release as
  the engine.
- **Tasks in an image derived from umbra's,** with penumbra inside.
  Rejected: umbra's release image is chiseled, and would gain Python and
  its packages, and penumbra's version would be tied to the render's.
- **The farm's image for every job.** Rejected: changing it would resume
  suspended tasks on another build, which refuses their checkpoints.
- **One database server, PostgreSQL.** Rejected: a farm of a few machines
  would run a database server it does not need. SQLAlchemy keeps it a
  choice.
- **The standard library's HTTP server.** Rejected: the routing, the
  validation, the streaming of output and the contract between three
  programs would be written by hand.
- **Reading the exit status from metrics** that umbra or the agent
  exports. Rejected: a scrape can miss the last moments of a process, and
  a process killed exports nothing. Podman keeps the exit status until the
  container is removed.
- **A lock file in the run directory.** Rejected: locks on shared file
  systems are unreliable, and umbra would not honor it.

## Consequences

- A host needs podman, the NVIDIA driver with its CDI specification for
  its GPUs, a user of its own, and the farm's shared mounts. Its agent is
  then one container.
- A host that dies holds its task for L seconds before the task is queued
  again.
- The engine's database holds the queue and its history only, and can be
  replaced by another of the databases SQLAlchemy reaches.
- The agent is where the host's own figures, such as its GPUs' load, can
  be exported when penumbra exports metrics.
- Upgrading the farm's image takes effect for the jobs rendered after it.
  Jobs already queued finish on their own build.
