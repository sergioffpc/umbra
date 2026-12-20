# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The engine's API as Pydantic models.

The models are the contract between the engine, its agents and its
clients. The engine serves them as JSON over HTTP, and validates every
request against them.

The models of the public API describe jobs, tasks, invocations and hosts.
The command line and any other client use them. The models of the agents'
API are internal to a release, since an engine and its agents are of one
version (docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).

The terms come from docs/adr/0054-penumbra-is-umbras-render-farm-manager.md:

- A job is what a user submits: a scene and the options of ``umbra
  render`` that choose its frames and where they go, split into tasks.
- A task is one run, ``umbra render --frames=a..b``, in a run directory of
  its own.
- An invocation is one process that runs a task on a host. A task that is
  suspended and resumed, or retried, has several.
"""

import enum

import pydantic


class TaskState(enum.StrEnum):
    """Where a task is in its life."""

    # Waiting for a host.
    QUEUED = "queued"
    # An invocation of the task runs on a host.
    RUNNING = "running"
    # It rendered every frame: umbra exited with 0.
    COMPLETED = "completed"
    # It failed with 2, or with 1, a signal or another status past its
    # retries.
    FAILED = "failed"
    # Someone stopped it. A running task suspends to its checkpoint, and a
    # queued one leaves the queue. Rendering the job again resumes it.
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

    # It takes tasks.
    ENABLED = "enabled"
    # ``penumbra host disable`` took it out of the farm.
    DISABLED = "disabled"
    # The engine took it out after K host faults in a row. It stays out
    # until someone enables it.
    QUARANTINED = "quarantined"


class InvocationState(enum.StrEnum):
    """Where an invocation is in its life."""

    # The engine handed it to the host, and its container runs.
    RUNNING = "running"
    # It exited, with its exit status.
    EXITED = "exited"
    # Its host was silent for L. The task is queued again, unless stopped.
    LOST = "lost"
    # It never ran, for a fault of its host's own. The host could not pull
    # the image, or could not start the container.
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


class TaskSubmission(Model):
    """A task of a resolved job."""

    name: str = pydantic.Field(
        min_length=1,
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

    The engine checks only what its own state shows.
    """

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
    tasks: list[TaskSubmission] = pydantic.Field(
        min_length=1, description="Its tasks, in the order of their frames."
    )


class TaskView(Model):
    """A task, as the engine holds it."""

    job: int
    name: str
    first: float
    last: float
    step: float
    directory: str
    state: TaskState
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
    state: JobState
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
        description="Why its host could not run it, for a faulted one."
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
    gpus: int
    memory: int = pydantic.Field(description="In bytes.")
    version: str
    reason: str | None = pydantic.Field(
        description="Why it takes no work, if it does not."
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


# The models of the agents' API, internal to a release.


class Introduction(Model):
    """An agent's introduction of its host."""

    host: str = pydantic.Field(min_length=1)
    version: str
    cpus: int
    gpus: int
    memory: int


class Welcome(Model):
    """The engine's answer to an introduction: what the agent needs.

    It holds the heartbeat period H, the fencing F, the grace period and
    the farm's mounts.
    """

    heartbeat: float
    fence: float
    grace: float
    mounts: list[str]


class Heartbeat(Model):
    """An agent's heartbeat."""

    host: str
    invocation: int | None = None
    output: list[str] = []
    missing: list[str] = pydantic.Field(
        default=[], description="The farm's mounts the host lacks."
    )


class HeartbeatAnswer(Model):
    """The engine's answer to a heartbeat, which carries its orders."""

    stop: bool = pydantic.Field(
        description="Whether to stop the invocation of the heartbeat."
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
    arguments: list[str] = pydantic.Field(
        description="The arguments of umbra in the container."
    )


class Report(Model):
    """How an invocation ended, as its agent saw it."""

    host: str
    invocation: int
    exit_status: int | None = pydantic.Field(
        default=None, description="Its exit status, when it ran."
    )
    fault: str | None = pydantic.Field(
        default=None,
        description="Why it could not run, a fault of the host's own.",
    )


class Acknowledgement(Model):
    """The engine's answer that it recorded a call."""

    acknowledged: bool = True


class Goodbye(Model):
    """An agent that stops."""

    host: str
