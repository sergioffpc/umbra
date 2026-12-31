# Hosts run umbra in containers an agent starts

Revised by docs/adr/0079-the-agent-drives-podman-through-its-rest-api.md.
The agent speaks podman's REST API over the host's socket, and the penumbra
image is chiseled, with no podman in it.

Revised by docs/adr/0083-the-engine-runs-on-sqlite-postgresql-and-mariadb.md.
The engine supports three databases, SQLite, PostgreSQL and MariaDB, and the
penumbra image holds a driver for each.

Revised by docs/adr/0085-a-host-gives-up-an-invocation-it-does-not-have.md.
The engine waits L seconds only for a silent host. A host that says it does
not have an invocation loses it without that wait.

Revised by docs/adr/0089-a-penumbra-job-uses-one-kind-of-device.md. Only the
container of a GPU job's task gets the host's GPUs, and the agent asks umbra
which GPUs it can use.

Revised by docs/adr/0103-penumbra-host-add-installs-the-agent-over-ssh.md.
`penumbra host add` installs the agent over the administrator's SSH, and the
engine still never reaches a host. The agent moves to the engine's version by
itself.

This decision revises docs/adr/0005-releases-are-a-chiseled-image.md. A
release also carries the `penumbra` image and the wheel of penumbra's
command line.

penumbra hands tasks to the farm's hosts
(docs/adr/0054-penumbra-is-umbras-render-farm-manager.md). On each host,
something has to do four things:

- start `umbra render`;
- send it SIGTERM and wait out its grace period;
- read its exit status;
- keep its output.

Every host must run the same build for the whole of a job. A run resumes
only on the build that suspended it
(docs/adr/0031-a-cluster-runs-one-build-of-umbra.md). And a host that the
engine can no longer reach must stop writing into a run directory that
another host has taken over. umbra does not lock its run directory.

## The decision

- **The engine**, `penumbra engine`, is one daemon. It holds the queue, the
  hosts and the history of every invocation.
  - **State.** The engine keeps its state in an SQL database through
    SQLAlchemy Core, and Alembic migrates the schema. The database is a
    file of SQLite by default. It can be any database SQLAlchemy reaches by
    its URL, such as PostgreSQL or MySQL. Only the engine connects to it.
  - **API.** The engine serves a JSON API over HTTP with FastAPI. Its
    Pydantic models are the contract with the agents, the command line and
    any other client. The part the command line uses is public. The
    OpenAPI description the engine serves documents it
    (docs/adr/0054-penumbra-is-umbras-render-farm-manager.md). The agents'
    part is internal to a release, since an engine and its agents are of
    one version.
  - **Output.** The engine keeps each invocation's output in a file of its
    own, not in the database. It forgets a finished job, with its output,
    after a retention period.
- **The agent**, `penumbra agent`, runs on every host. It runs as a
  container itself, with the rootless podman socket of a user of its own.
  - The agent introduces itself to the engine when it starts. So a host
    joins the farm by starting its agent.
  - The agent asks the engine for work over HTTP. It sends a heartbeat
    with the output of its invocation.
  - The engine never connects to a host. What it wants of an agent, such
    as stopping a task, comes back in the answer to a heartbeat.
- **Each invocation is a container** of umbra's release image
  (docs/adr/0005-releases-are-a-chiseled-image.md).
  - The agent starts it with the host's GPUs, the host network, and the
    farm's shared mounts at the same paths. The engine's configuration
    lists those mounts.
  - An agent on a host that lacks a mount takes no work, and says why.
  - The agent waits for the container's exit status and sends it to the
    engine. It removes the container once the engine has acknowledged the
    status.
  - Images stay cached on the host. The agent removes the digests no active
    job uses.
- **A job pins its image by digest.** When a job is rendered, the command
  line resolves an image to its digest. The image is the farm's current
  one, or the one `--image` names. The job keeps that digest. Each of its
  invocations runs that digest, its resumes included, whatever the farm's
  current image becomes.
- **The exit status alone decides** what happens to a task:

  | Status | The task |
  | --- | --- |
  | 0 | completed |
  | 75 | suspended: queued again, first of its job, unless it was stopped |
  | 1, or a death by a signal | failed: queued again, up to 2 retries, then failed |
  | 2 | failed, without a retry |
  | 130 | cancelled, by someone on the host: not queued again |

  A task that fails leaves the rest of its job running.
- **An agent fences itself.** Two timers keep two hosts from writing to one
  run directory:
  - An agent that cannot reach the engine for F seconds suspends its
    invocation. It sends SIGTERM, then SIGKILL after the grace period. It
    starts nothing until it reaches the engine again.
  - The engine takes a task as lost only after L seconds without a
    heartbeat. L is longer than F and the grace period together. The
    engine then queues the task again, first of its job.

  So by the time another host takes the task, the first host has stopped
  writing to its run directory. A lost task does not count as a retry.
- **A failing host is quarantined.** Some failures are the host's own: an
  image it cannot pull, or a container it cannot start. A host whose
  invocations fail K times in a row for such reasons takes no work.
  `penumbra host enable` puts it back. So a broken host does not use up
  the retries of the queue.
- **One farm token** guards the farm. It comes from `PENUMBRA_TOKEN` or a
  file only its owner can read. The engine, the agents and the command line
  hold it. The engine answers nothing without it. Who rendered a job is the
  submitter's `$USER`, shown and never trusted. The engine speaks plain
  HTTP. TLS is a proxy's in front of it.
- **One image, `penumbra`, holds the engine and the agent.** It is tagged
  as umbra's release is. An engine refuses an agent of another version,
  naming both. The command line is a wheel among the release's assets. It
  is installed with pipx on the submitting machines.

## Considered options

- **No agent: the engine starts each container over SSH.** A host would
  then need no agent. Rejected: SIGTERM and the grace period would cross a
  connection that may drop. The engine would hold a key to every host.
  Only the absence of a connection would say a host is gone.
- **An agent installed on the host.** Rejected: a container of its own is
  installed, upgraded and removed as one image, with the same release as
  the engine.
- **Tasks in an image derived from umbra's,** with penumbra inside.
  Rejected: umbra's release image is chiseled, and would gain Python and
  its packages. penumbra's version would also be tied to the render's.
- **The farm's image for every job.** Rejected: changing the image would
  resume suspended tasks on another build. That build refuses their
  checkpoints.
- **One database server, PostgreSQL.** Rejected: a farm of a few machines
  would run a database server it does not need. SQLAlchemy keeps the
  database a choice.
- **The standard library's HTTP server.** Rejected: penumbra would write by
  hand the routing, the validation, the streaming of output and the
  contract between three programs.
- **Reading the exit status from metrics** that umbra or the agent exports.
  Rejected: a scrape can miss the last moments of a process. A process
  killed exports nothing. Podman keeps the exit status until the container
  is removed.
- **A lock file in the run directory.** Rejected: locks on shared file
  systems are unreliable, and umbra would not honor the lock.

## Consequences

- A host needs four things: podman, the NVIDIA driver with its CDI
  specification for its GPUs, a user of its own, and the farm's shared
  mounts. Its agent is then one container.
- A host that dies holds its task for L seconds. Then the task is queued
  again.
- The engine's database holds only the queue and its history. Another of
  the databases SQLAlchemy reaches can replace it.
- The agent is where the host's own figures, such as its GPUs' load, can
  be exported when penumbra exports metrics.
- Upgrading the farm's image takes effect for the jobs rendered after it.
  Jobs already queued finish on their own build.
