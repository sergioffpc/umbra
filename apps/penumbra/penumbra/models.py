# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""What the engine, its agents and its clients say to each other. This file
owns what a job, a task and an invocation are.

A job. A job is what a user submits: a scene, and which of its frames to
render (docs/adr/0054-penumbra-is-umbras-render-farm-manager.md). It is
often too much for one machine, so penumbra splits it.

A task. A task is a few consecutive frames of a job: one, or as many as
--chunk says. One host renders them, as one run of ``umbra render
--frames=a..b``. Each task has a run directory of its own, the directory
that the run writes its images into. So two hosts that render one job never
write the same file. The task has the name of its run directory:

- ``1-8`` renders frames 1 to 8;
- ``1-15x2`` renders every second frame from 1 to 15.

A kind of device. umbra renders on CPUs or on GPUs, and never on both in one
run. The two do not render quite alike, for example at the edge of a curve, so
an animation of both could flicker. So a job has one kind, which its user
chooses and which never changes. Every invocation of the job renders on that
kind, also one that goes on with the work of another
(docs/adr/0089-a-penumbra-job-uses-one-kind-of-device.md).

A kind of job. A job renders, denoises or encodes
(docs/adr/0104-a-denoise-is-a-job-that-follows-the-job-it-needs.md). A render
job is split into tasks, as above. A denoise job has one task, with no
run directory and no frames of its own: one run of ``umbra denoise``, which
denoises the frames of the job's scene, settings and root that are on disk.
An encode job has one task too: one run of ``umbra encode``, which makes the
movies of those frames. It encodes on the CPU, so its kind of device is CPU.

A job that follows another. A job may name another job that it follows, by the
other's number. Its task waits while that job is queued or running, and no host
takes it. Once that job has ended:

    the job it follows        the job
    ──────────────────        ──────────────────────────────────────
    completed                 its task may be taken by a host
    stopped                   is stopped, and never runs
    failed                    fails, and never runs; the reason names
                              the job it follows

A job follows only a job of the same scene, settings and root. Stopping a job
stops the jobs that follow it too. For example:

    job 12, render of shot010, frames 1 to 240
    └── job 13, denoise of shot010, after job 12: waits until job 12 completed
        └── job 14, encode of shot010, after job 13: waits until job 13
            completed

An invocation. An invocation is one process of umbra that runs a task on
a host. Most tasks need one. But a task may be suspended and go on later, or
fail and be tried again, or lose its host. Each time, another invocation
goes on with it, perhaps on another host. For example:

    job 12, frames 1 to 24, 8 per task
    ├── task 1-8
    │   └── invocation 31, on gpu01: exited with 0
    ├── task 9-16
    │   ├── invocation 32, on gpu02: lost, the host went silent
    │   └── invocation 34, on gpu01: runs
    └── task 17-24
        └── invocation 33, on gpu03: runs

The life of a task. A host takes a queued task, and an invocation of it runs.
How the invocation ends decides what follows (penumbra.exit_status):

    queued ──▶ running ──▶ completed, failed, cancelled or stopped
      ▲           │
      └───────────┘
      suspended, lost, or to be tried again

A user may also stop a task that is queued. It then goes from queued to
stopped.

The models. Each class below is a Pydantic model: it lists the fields of a
message and their types. The messages are JSON over HTTP. The engine checks
each request against its model, and refuses one that does not fit. The
classes are in two groups:

- those of the public API, for the command line and any other client. The
  engine describes them in its OpenAPI document (penumbra.engine.api);
- those of the agents' API, at the end of the file. They are internal to a
  release, since an engine works only with agents of its own version
  (docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).

Times are in seconds since the epoch, the start of 1970 in UTC. A frame is
named by its time code, its place on the scene's timeline, such as 101 or
101.5 (include/umbra/base/quantity/time_code.h).
"""

import enum

import pydantic

# The docstrings and the descriptions of the public models are not only for
# the reader of this file: the engine shows them in its OpenAPI document.


class DeviceKind(enum.StrEnum):
    """The kind of device that a job renders on, in umbra's own words."""

    CPU = "cpu"
    GPU = "gpu"


class JobKind(enum.StrEnum):
    """What a job runs: umbra render for each of its tasks, or umbra denoise
    or umbra encode once."""

    RENDER = "render"
    DENOISE = "denoise"
    ENCODE = "encode"


class TaskState(enum.StrEnum):
    """Where a task is in its life."""

    # Waiting for a host.
    QUEUED = "queued"
    # An invocation of the task runs on a host.
    RUNNING = "running"
    # It did all its work: umbra exited with 0.
    COMPLETED = "completed"
    # umbra exited with 2, a usage error. Or umbra failed in another way more
    # often than the farm retries. Or the job that its job follows failed.
    FAILED = "failed"
    # Someone stopped it, or the job that its job follows. If it ran, umbra
    # kept its work. If it was queued, it left the queue. Submitting the job
    # again goes on with it.
    STOPPED = "stopped"
    # Someone on its host cancelled it: umbra exited with 130.
    CANCELLED = "cancelled"


# The states of a task that is in the queue or on a host.
ACTIVE_TASK_STATES = frozenset({TaskState.QUEUED, TaskState.RUNNING})


class JobState(enum.StrEnum):
    """Where a job is, from the states of its tasks."""

    # No task runs, and some wait for a host.
    QUEUED = "queued"
    # Some task runs.
    RUNNING = "running"
    # Every task completed.
    COMPLETED = "completed"
    # No task is active, and some failed or were cancelled.
    FAILED = "failed"
    # No task is active, failed or cancelled, and some were stopped.
    STOPPED = "stopped"


class HostState(enum.StrEnum):
    """Whether a host takes work."""

    # It may take tasks.
    ENABLED = "enabled"
    # ``penumbra host disable`` took it out of the farm.
    DISABLED = "disabled"
    # The engine took it out after K faults of the host's own in a row. It
    # stays out until someone enables it.
    QUARANTINED = "quarantined"


class InvocationState(enum.StrEnum):
    """Where an invocation is in its life."""

    # The engine gave it to the host, and has not heard that it ended. The
    # host may still be downloading the image.
    RUNNING = "running"
    # It exited, with its exit status. Or it was stopped before its container
    # started, which counts as 75 (penumbra.exit_status).
    EXITED = "exited"
    # Its host sent no heartbeat for more than L seconds, or said that it does
    # not have the invocation. The task is queued again, unless someone stopped
    # it.
    LOST = "lost"
    # It gave no exit status, by a fault of its host's own: the host could not
    # download the image, could not start the container, or went down while the
    # container ran.
    FAULTED = "faulted"


class Model(pydantic.BaseModel):
    """A model of the API. It refuses unknown fields."""

    model_config = pydantic.ConfigDict(extra="forbid")


class ErrorDetail(Model):
    """What went wrong."""

    status: int = pydantic.Field(description="The HTTP status.")
    message: str = pydantic.Field(
        description="A sentence a person can read, as the command line"
        " shows it."
    )


class ErrorBody(Model):
    """The body of every error the engine answers."""

    error: ErrorDetail


class Farm(Model):
    """The farm, as a client needs it to resolve a job."""

    version: str = pydantic.Field(description="The engine's version.")
    image: str = pydantic.Field(
        description="The farm's current umbra image, which a job pins by"
        " digest when it names none."
    )
    mounts: list[str] = pydantic.Field(
        description="The farm's shared mounts, at the same paths on every"
        " host and submitting machine."
    )


class HostNeeds(Model):
    """What a host needs to join the farm, as ``penumbra host add`` reads it.

    An agent whose version the engine refuses reads it too, to run the
    engine's version. So agents of other versions read it, and it takes
    fields that it does not know, as an engine of a later version may send.
    """

    model_config = pydantic.ConfigDict(extra="ignore")

    version: str = pydantic.Field(
        description="The engine's version, which every agent has to have."
    )
    image: str = pydantic.Field(
        description="The penumbra image of that version, which the agents"
        " run."
    )
    mounts: list[str] = pydantic.Field(
        description="The farm's shared mounts, which every host has at the"
        " same paths."
    )
    grace: float = pydantic.Field(
        description="The seconds from SIGTERM to SIGKILL of a stopped task."
        " An agent that stops waits as long for its task."
    )


class TaskSubmission(Model):
    """A task of a resolved job."""

    # The table of tasks has room for this length (penumbra.engine.schema).
    name: str = pydantic.Field(
        min_length=1,
        max_length=255,
        description="The name umbra gives its run directory: <a>-<b>, or"
        " <a>-<b>x<step>.",
        examples=["1-4"],
    )
    first: float = pydantic.Field(description="Its first time code.")
    last: float = pydantic.Field(description="Its last time code.")
    step: float = pydantic.Field(
        default=1, gt=0, description="The time codes between two frames."
    )
    directory: str = pydantic.Field(
        min_length=1, description="Its run directory, absolute."
    )


class JobSubmission(Model):
    """A job that its client resolved.

    The engine checks only what its own state shows. A render job gives its
    tasks. A denoise job and an encode job give none, and the engine makes
    their one task.
    """

    kind: JobKind = pydantic.Field(
        default=JobKind.RENDER,
        description="What the job runs: umbra render for each of its tasks,"
        " or umbra denoise or umbra encode once.",
    )
    after: int | None = pydantic.Field(
        default=None,
        description="The id of the job that this one follows, if any. Its"
        " tasks wait until that job completed. They are stopped when it is"
        " stopped, and fail when it fails. The engine refuses an id that it"
        " does not know, a job of another scene, settings or root, and a job"
        " that ended without completing.",
    )
    frames: str | None = pydantic.Field(
        default=None,
        description="For a denoise job, the --frames of umbra denoise:"
        " <start>..<end>. None denoises every frame on disk. A render job"
        " gives its frames in its tasks.",
        examples=["1..240"],
    )
    overwrite: bool = pydantic.Field(
        default=False,
        description="For a denoise job, whether umbra denoise denoises again"
        " the frames that have the layer umbraDenoise. For an encode job,"
        " whether umbra encode replaces the movies that exist.",
    )
    layer: str | None = pydantic.Field(
        default=None,
        min_length=1,
        description="For an encode job, the --layer of umbra encode: the"
        " layer that its movies show. None lets umbra encode choose it.",
        examples=["umbraDenoise"],
    )

    name: str = pydantic.Field(min_length=1, description="The job's name.")
    user: str = pydantic.Field(
        min_length=1, description="Who submits it: shown, never trusted."
    )
    scene: str = pydantic.Field(
        min_length=1, description="The scene's USD file, absolute."
    )
    settings: str | None = pydantic.Field(
        default=None,
        description="The name of the RenderSettings prim of"
        " --render-settings; none for the stage's.",
    )
    root: str = pydantic.Field(
        min_length=1, description="The root of the run directories."
    )
    image: str = pydantic.Field(
        min_length=1,
        description="umbra's release image, pinned by digest:"
        " <repository>@sha256:<digest>.",
    )
    device_kind: DeviceKind = pydantic.Field(
        default=DeviceKind.CPU,
        description="The kind of device that every task of the job renders"
        " on. Only a host with a GPU takes a task of a GPU job. An encode"
        " job is a CPU job.",
    )
    tasks: list[TaskSubmission] = pydantic.Field(
        default=[],
        description="The tasks of a render job, at least one, in the order"
        " of their frames. A denoise job and an encode job give none.",
    )

    @pydantic.model_validator(mode="after")
    def _fits_its_kind(self) -> "JobSubmission":
        """Refuses the fields that the job's kind does not take."""
        if self.kind == JobKind.RENDER:
            if not self.tasks:
                raise ValueError("a render job needs at least one task")
            if self.frames is not None or self.overwrite:
                raise ValueError(
                    "a render job gives its frames in its tasks, and takes"
                    " no frames and no overwrite"
                )
        elif self.tasks:
            raise ValueError(
                f"the {self.kind} job has one task, which the engine makes:"
                " it takes no tasks"
            )
        if self.kind == JobKind.ENCODE:
            if self.frames is not None:
                raise ValueError(
                    "an encode job encodes every frame, and takes no frames"
                )
            if self.device_kind != DeviceKind.CPU:
                raise ValueError("an encode job encodes on the CPU")
        elif self.layer is not None:
            raise ValueError(f"the {self.kind} job takes no layer")
        return self


class TaskView(Model):
    """A task, as the engine holds it."""

    job: int
    name: str = pydantic.Field(
        description="The name of its run directory, or its job's kind for the"
        " one task of a denoise or encode job."
    )
    first: float | None = pydantic.Field(
        description="Its first time code; none for a denoise or encode task."
    )
    last: float | None = pydantic.Field(
        description="Its last time code; none for a denoise or encode task."
    )
    step: float
    directory: str | None = pydantic.Field(
        description="Its run directory; none for a denoise or encode task."
    )
    state: TaskState
    reason: str | None = pydantic.Field(
        default=None,
        description="Why it ended without running, when the job that its job"
        " follows did not complete.",
    )
    host: str | None = pydantic.Field(
        description="The host of its last invocation, if any."
    )
    attempts: int = pydantic.Field(
        description="Its invocations that failed with 1 or a signal."
    )
    invocations: int = pydantic.Field(description="Its invocations.")


class JobView(Model):
    """A job, as the engine holds it."""

    id: int
    name: str
    user: str
    scene: str
    settings: str | None
    root: str
    image: str
    kind: JobKind = pydantic.Field(
        default=JobKind.RENDER, description="What the job runs."
    )
    after: int | None = pydantic.Field(
        default=None, description="The id of the job that it follows, if any."
    )
    frames: str | None = pydantic.Field(
        default=None,
        description="The --frames of a denoise job, if given.",
    )
    overwrite: bool = pydantic.Field(
        default=False,
        description="Whether a denoise job denoises again the frames that"
        " have the layer umbraDenoise, or an encode job replaces the movies"
        " that exist.",
    )
    layer: str | None = pydantic.Field(
        default=None,
        description="The --layer of an encode job, if given.",
    )
    device_kind: DeviceKind = pydantic.Field(
        description="The kind of device that its tasks run on."
    )
    state: JobState
    waits: str | None = pydantic.Field(
        description="Why no host can take its queued tasks, if none can: the"
        " job that it follows has not completed, or no enabled host has the"
        " kind of device."
    )
    reason: str | None = pydantic.Field(
        default=None,
        description="Why it ended without running, when the job that it"
        " follows did not complete.",
    )
    submitted: float = pydantic.Field(description="Seconds since the epoch.")
    finished: float | None = pydantic.Field(
        description="When its last active task ended, in seconds since the"
        " epoch; none while it is active."
    )
    tasks: int = pydantic.Field(description="Its tasks.")
    done: int = pydantic.Field(description="Its tasks completed.")
    failed: int = pydantic.Field(description="Its tasks failed or cancelled.")


class JobDetail(JobView):
    """A job with its tasks."""

    task_list: list[TaskView]


class InvocationView(Model):
    """An invocation of a task, as the engine holds it."""

    id: int
    job: int
    task: str
    host: str
    started: float
    ended: float | None
    state: InvocationState
    exit_status: int | None
    fault: str | None = pydantic.Field(
        description="The fault of its host that ended it, for a faulted one."
    )


class UmbraAnswer(pydantic.BaseModel):
    """A part of a host's devices, as umbra describes it.

    umbra's image may be of another release than penumbra, and may describe
    more. So the model takes fields that it does not know, and leaves them
    out.
    """

    model_config = pydantic.ConfigDict(extra="ignore")


class Cache(UmbraAnswer):
    """A cache of a CPU node's cores."""

    name: str = pydantic.Field(
        description="L1d, L1i, L2, L3: the level, then d for data or i for"
        " instructions.",
        examples=["L1d"],
    )
    size_bytes: int = pydantic.Field(
        description="The size of one instance; 0 when unknown."
    )
    cores_per_instance: int = pydantic.Field(
        description="How many cores share one instance."
    )
    instances: int = pydantic.Field(
        description="How many instances the core group has."
    )


class CoreGroup(UmbraAnswer):
    """The cores of a CPU node that are alike, and their caches."""

    cores: int
    caches: list[Cache]


class CpuNode(UmbraAnswer):
    """A CPU node: the cores of one NUMA node, and the memory local to it."""

    name: str = pydantic.Field(
        description="Its name as a render device.", examples=["cpu0"]
    )
    model: str = pydantic.Field(examples=["AMD EPYC 9354"])
    numa_node: int
    cores: int
    threads: int
    memory_bytes: int
    cache_line_bytes: int = pydantic.Field(description="0 when unknown.")
    core_groups: list[CoreGroup]


class Gpu(UmbraAnswer):
    """A GPU of a host, usable or not."""

    name: str | None = pydantic.Field(
        description="Its name as a render device; none when umbra cannot use"
        " it.",
        examples=["gpu0"],
    )
    ordinal: int = pydantic.Field(description="Its CUDA ordinal.")
    product: str = pydantic.Field(
        description="The product name; empty when CUDA cannot read it.",
        examples=["NVIDIA RTX 6000 Ada"],
    )
    compute_capability: str = pydantic.Field(
        description="The generation of its processor, <major>.<minor>.",
        examples=["8.9"],
    )
    memory_bytes: int
    numa_node: int | None = pydantic.Field(
        description="The NUMA node it is attached to, when the host says."
    )
    usable: bool = pydantic.Field(description="Whether umbra can use it.")
    reason: str | None = pydantic.Field(
        description="Why umbra cannot use it, for one it cannot."
    )


class Devices(UmbraAnswer):
    """A host's devices, as ``umbra devices --json`` describes them."""

    cpus: list[CpuNode] = pydantic.Field(description="Its CPU nodes.")
    gpus: list[Gpu] = pydantic.Field(description="Its GPUs, in CUDA order.")
    driver: str | None = pydantic.Field(
        description="The NVIDIA driver's version, when umbra could read it."
    )
    gpu_error: str | None = pydantic.Field(
        default=None, description="Why umbra could not look for GPUs, if not."
    )


class HostSystem(Model):
    """The software of a host, as its agent reads it."""

    podman: str | None = pydantic.Field(
        description="podman's version; none when podman did not say."
    )
    os: str | None = pydantic.Field(
        description="The name of the host's OS, as podman gives it.",
        examples=["ubuntu"],
    )
    release: str | None = pydantic.Field(
        description="The release of the OS.", examples=["26.04"]
    )
    kernel: str = pydantic.Field(description="The release of Linux.")
    started: float = pydantic.Field(
        description="When the agent started, in seconds since the epoch."
    )


class HostView(Model):
    """A host, as the engine holds it."""

    name: str
    state: HostState
    online: bool = pydantic.Field(
        description="Whether its agent sent a heartbeat within L."
    )
    task: str | None = pydantic.Field(
        description="The task it runs, <job>/<task>, if any."
    )
    cpus: int
    gpus: int = pydantic.Field(
        description="The GPUs that umbra can use on it. 0 until its agent has"
        " asked umbra."
    )
    memory: int = pydantic.Field(description="In bytes.")
    version: str
    reason: str | None = pydantic.Field(
        description="Why it takes no work, if it does not."
    )
    destination: str | None = pydantic.Field(
        default=None,
        description="What ssh takes to reach it, such as farm@render07, as"
        " penumbra host add recorded it. None for a host whose agent was"
        " started by hand.",
    )
    system: HostSystem | None = pydantic.Field(
        default=None,
        description="Its software; none until its agent has said, as one of"
        " an older build does not.",
    )
    devices: Devices | None = pydantic.Field(
        default=None,
        description="Its devices, as umbra describes them; none until its"
        " agent has asked umbra, or when umbra's image is too old to say.",
    )


class DatabaseKind(enum.StrEnum):
    """The kind of the engine's database
    (docs/adr/0083-the-engine-runs-on-sqlite-postgresql-and-mariadb.md)."""

    SQLITE = "sqlite"
    POSTGRESQL = "postgresql"
    MARIADB = "mariadb"


class HostCounts(Model):
    """The farm's hosts, counted by what they do.

    Each host counts once: offline, whatever its state, or else by its state.
    """

    total: int = pydantic.Field(description="Every host.")
    enabled: int = pydantic.Field(description="Online, and enabled.")
    disabled: int = pydantic.Field(description="Online, and disabled.")
    quarantined: int = pydantic.Field(description="Online, and quarantined.")
    offline: int = pydantic.Field(
        description="Whose agent sent no heartbeat within L, or said goodbye."
    )


class GpuGroup(Model):
    """The GPUs of the farm of one product, one size and, for those that
    umbra cannot use, one reason."""

    product: str = pydantic.Field(
        description="The product name; empty when CUDA cannot read it.",
        examples=["NVIDIA RTX 6000 Ada"],
    )
    memory_bytes: int = pydantic.Field(description="The memory of each.")
    count: int = pydantic.Field(description="How many GPUs the group has.")
    reason: str | None = pydantic.Field(
        description="Why umbra cannot use them; none for those it can."
    )


class DeviceTotals(Model):
    """The devices of the hosts that are not offline, added up."""

    hosts: int = pydantic.Field(
        description="The hosts counted: those that are not offline."
    )
    cpu_nodes: int = pydantic.Field(
        description="The CPU nodes: one per NUMA node of each host."
    )
    cores: int = pydantic.Field(description="The cores of the CPU nodes.")
    memory_bytes: int = pydantic.Field(
        description="The memory of the CPU nodes."
    )
    gpus: list[GpuGroup] = pydantic.Field(
        description="The GPUs that umbra can use, most first."
    )
    unusable: list[GpuGroup] = pydantic.Field(
        description="The GPUs that umbra cannot use, most first."
    )
    unknown: list[str] = pydantic.Field(
        description="The hosts counted whose agents have not sent their"
        " devices, which add none."
    )


class FarmView(Model):
    """The farm as a whole: its engine, the totals of its hosts, and the
    hosts."""

    version: str = pydantic.Field(description="The engine's version.")
    commit: str = pydantic.Field(
        description="The git commit that the engine is built from, in full;"
        " unknown in a source tree."
    )
    started: float = pydantic.Field(
        description="When the engine started, in seconds since the epoch."
    )
    now: float = pydantic.Field(
        description="The engine's time as it answered, in seconds since the"
        " epoch."
    )
    image: str = pydantic.Field(description="The farm's current umbra image.")
    mounts: list[str] = pydantic.Field(description="The farm's shared mounts.")
    database: DatabaseKind = pydantic.Field(
        description="The kind of the engine's database, without its URL."
    )
    host_counts: HostCounts = pydantic.Field(
        description="The hosts, counted by what they do."
    )
    devices: DeviceTotals = pydantic.Field(
        description="The devices of the hosts that are not offline, added"
        " up."
    )
    hosts: list[HostView] = pydantic.Field(description="The hosts, by name.")


class Destination(Model):
    """The SSH destination of a host, as ``penumbra host add`` records it."""

    destination: str = pydantic.Field(
        min_length=1,
        description="What ssh takes to reach the host, such as"
        " farm@render07.",
    )


class OutputKind(enum.StrEnum):
    """What a line of the farm's output is."""

    # A line an invocation wrote.
    OUTPUT = "output"
    # An event of the engine, such as a task done, retried or lost, or a
    # host quarantined.
    EVENT = "event"


class OutputLine(Model):
    """A line of the farm's output, as the engine streams it."""

    kind: OutputKind
    time: float
    job: int | None
    task: str | None
    host: str | None
    invocation: int | None
    text: str


# The models of the agents' API, internal to a release. penumbra.agent.agent
# says when an agent sends each.


class Introduction(Model):
    """An agent's introduction of its host."""

    # The table of hosts has room for this length (penumbra.engine.schema).
    host: str = pydantic.Field(min_length=1, max_length=255)
    version: str
    cpus: int
    gpus: int = pydantic.Field(
        description="The GPUs that umbra can use, as far as the agent knows."
        " 0 before umbra has said."
    )
    memory: int
    system: HostSystem | None = None
    devices: Devices | None = pydantic.Field(
        default=None,
        description="The host's devices, if umbra has described them. None"
        " leaves those that the engine has.",
    )


class Welcome(Model):
    """The engine's answer to an introduction: what the agent needs.

    It holds the heartbeat period H, the fencing F, the grace period, the
    farm's mounts and the farm's umbra image, in which the agent asks umbra
    for the host's GPUs.
    """

    heartbeat: float
    fence: float
    grace: float
    mounts: list[str]
    image: str


class Heartbeat(Model):
    """An agent's heartbeat."""

    host: str
    invocation: int | None = pydantic.Field(
        default=None,
        description="The invocation of the host, if it has one. Its container"
        " runs, or the host still downloads its image.",
    )
    absent: int | None = pydantic.Field(
        default=None,
        description="The invocation that the engine's last answer named as"
        " running, if the host does not have it.",
    )
    output: list[str] = []
    missing: list[str] = pydantic.Field(
        default=[], description="The farm's mounts the host lacks."
    )
    gpus: int | None = pydantic.Field(
        default=None,
        description="The GPUs that umbra can use on the host. None leaves the"
        " count that the engine has.",
    )
    devices: Devices | None = pydantic.Field(
        default=None,
        description="The host's devices, as umbra described them. The agent"
        " sends them once umbra has answered. None leaves those that the"
        " engine has.",
    )


class HeartbeatAnswer(Model):
    """The engine's answer to a heartbeat, which carries its orders."""

    stop: bool = pydantic.Field(
        description="Whether to stop the invocation of the heartbeat."
    )
    running: int | None = pydantic.Field(
        description="The invocation that runs on the host, as far as the"
        " engine knows, if any."
    )
    lines: int = pydantic.Field(
        description="How many lines of output the engine holds of the"
        " heartbeat's invocation, those of the heartbeat included. 0 if the"
        " heartbeat names none, or one that the engine does not know."
    )
    images: list[str] = pydantic.Field(
        description="The images of the active jobs, which the host keeps."
    )


class Take(Model):
    """An agent's request for a task."""

    host: str


class Assignment(Model):
    """A task handed to a host: one invocation to run."""

    invocation: int
    job: int
    task: str
    image: str
    device_kind: DeviceKind = pydantic.Field(
        description="The kind of its job. The container of a GPU one gets the"
        " host's GPUs."
    )
    arguments: list[str] = pydantic.Field(
        description="The arguments of umbra in the container."
    )


class Report(Model):
    """How an invocation ended, as its agent saw it."""

    host: str
    invocation: int
    exit_status: int | None = pydantic.Field(
        default=None,
        description="Its exit status, when it ran. 75 when it was stopped"
        " before its container started.",
    )
    started: bool = pydantic.Field(
        default=True,
        description="Whether its container started, for one with an exit"
        " status.",
    )
    fault: str | None = pydantic.Field(
        default=None,
        description="The fault of the host that ended it, if one did.",
    )


class Acknowledgement(Model):
    """The engine's answer that it recorded a call."""

    acknowledged: bool = True


class Goodbye(Model):
    """An agent that stops."""

    host: str
