# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The rules of the farm. This file owns what a host is, and how the queue
works.

The farm is the engine's state: the jobs and their tasks, the hosts, and the
invocations, which penumbra.models explains. This file holds the rules by
which the state changes. It knows nothing of HTTP: penumbra.engine.api hands
it the requests (docs/adr/0054-penumbra-is-umbras-render-farm-manager.md,
docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).

A host. A host is a machine of the farm whose agent runs tasks. It runs one
task at a time, since one run of umbra may use the whole machine. A host is
in one of three states, and only an enabled one takes tasks:

- enabled, as every host is when it joins;
- disabled, by a user, such as for repairs. The task that it runs goes on to
  its end;
- quarantined, by the engine.

A host's version. The engine works only with agents of its own version. It
refuses the introduction of an agent of another one. It also refuses the
heartbeats and the requests for a task of a host that introduced itself to an
engine of another version, as one that ran before an upgrade of the engine.
The host's agent then introduces itself again, and is refused, and moves to
the engine's version (penumbra.agent.upgrade).

The engine also keeps what the host's agent says of it: its software, given in
the introduction, and its devices, as umbra describes them, given in the
introduction or in a heartbeat. A call without the devices keeps those that the
engine has. A host whose agent has not sent them has none, which the views show
as unknown (penumbra.agent.gpus).

Quarantine. Suppose that the disk of a host is full, so it cannot download an
image. It fails each task at once, and is free again for the next. Such a host
would run through the whole queue, and fail it all. So the engine tells two
kinds of failure apart:

- umbra ran, and failed. That is the task's failure.
- The host could not download the image, could not start the container, or
  went down while the container ran. That is a fault of the host. The task
  goes back into the queue, and the fault does not count as one of its
  retries.

After K faults in a row, 3 by default, the engine quarantines the host. It
takes no task until someone enables it again. An invocation whose umbra ran
and exited, with any status, sets the count back to 0.

The queue. The queue is first in, first out. A host that asks for a task gets
the first queued task of the oldest job, in the order of the job's frames.
There are no priorities, and no job interrupts another. For example, job 12
has tasks 1-8, 9-16 and 17-24, and job 13 has task 1-4:

    the queue      1-8   9-16   17-24  │  1-4
                   └──── job 12 ────┘     job 13

    gpu01 takes 1-8, and gpu02 takes 9-16:
                   17-24  │  1-4

    the host of 1-8 is lost:
                   1-8   17-24  │  1-4

Two kinds of device. A job renders on CPUs or on GPUs, as its user chose
(penumbra.models). A host tells how many GPUs umbra can use on it. A host
without one takes the tasks of CPU jobs only. A host with one or more takes
those of GPU jobs first, whatever the age of the jobs, since no other host can.
It takes one of a CPU job when no task of a GPU job waits. Within a kind, the
order is the one above. A task never changes its kind. So a GPU job waits for a
host with a GPU, even while other hosts are free. When no enabled host has one,
the job's view says so.

A job that follows another. A job may follow another job, as a denoise job
follows the render job whose frames it denoises, and an encode job the denoise
job (penumbra.models). No host takes its tasks until the job that it follows
has finished. The job followed decides as it finishes: when it completed, the
tasks may be taken; when it was stopped or failed, the tasks that follow it end
at once, stopped or failed, and never run. Each job so ended ends the jobs that
follow it in turn. A stop of a job stops the jobs that follow it at once, those
that wait and those that run, also once the job itself has ended. The engine
refuses a job that follows a job that it does not know, one of another scene,
settings or root, and one that ended without completing:

    job 12, render  ──▶  job 13, denoise, after 12  ──▶  job 14, after 13
    12 completed:        13 may run
    12 stopped:          13 stopped                       14 stopped
    12 failed:           13 failed, "job 12 ... failed"   14 failed

A task whose render was cut short goes first of its job, so that what was
begun is finished first. That is a task that was suspended, or that was lost,
or whose host had a fault. A task that failed, and gets a retry, goes
back to its own place among the frames.

What ends an invocation. One of four things does:

- umbra ends. Its exit status and the kind of the task's job alone decide
  what becomes of the task (penumbra.exit_status). A task that fails leaves
  the rest of its job running.
- The host has a fault, as above.
- The host is lost: its agent has sent no heartbeat for more than L seconds.
  The engine queues the task again, and counts no retry. By then the agent
  has stopped its umbra by itself, so two hosts do not write into one run
  directory (penumbra.agent.agent, on fencing and its limits).
- The host is there, but does not have the invocation, as the next paragraphs
  explain. The engine takes it as lost too, so the task is queued again and no
  retry is counted.

A stranded invocation. The engine records an invocation as running before its
agent hears of it. If the answer to the agent's call is lost on the network,
the engine counts an invocation that the host does not have. The same happens
if the agent is killed before it creates the container, if its report of a
fault is lost, or if someone removes the container. The host still sends
heartbeats, so it is not silent. But the engine would give it no other task,
since a host runs one at a time.

So the answer to each heartbeat names the invocation that the engine counts on
the host. If the host does not have it, the agent's next heartbeat says so.
The engine then ends the invocation as lost, and queues its task again.

A heartbeat that names no invocation is not enough to end one. The network may
deliver it late, after the agent took a task that it did not have yet when it
sent the heartbeat. An agent that answers for an invocation by its id cannot
be out of date in this way: a host that lacks an invocation never gets it
later.

A stop. A user may stop a job, or one task. A queued task leaves the queue at
once. For a task that runs, the engine notes the stop, and tells the agent in
the answer to its next heartbeat. umbra then writes its checkpoint and exits.
If the host still downloads the image, umbra never starts.
The task is stopped however its invocation ends, unless umbra had rendered
every frame: with exit status 0 it is completed. A stop deletes nothing, and
rendering the job again resumes it.

The end of a job. A job has finished when none of its tasks is queued or
running. The engine keeps it for the retention period, 7 days by default, and
then forgets it with its output. The rendered images stay, since they are not
the engine's.

How the state changes. The farm makes every change in one transaction of the
database, under one lock. A transaction is a group of changes that the
database makes as one: all of them, or none if the engine dies halfway. The
lock keeps two requests from giving one task to two hosts. That is enough,
since the engine is one process, and nothing else uses the database.
"""

import collections
from collections.abc import Callable, Iterable, Sequence
import dataclasses
import threading
import time

import pydantic
import sqlalchemy as sa

import penumbra
from penumbra import config as config_module
from penumbra import exit_status
from penumbra import frames
from penumbra import models
from penumbra.engine import database as database_module
from penumbra.engine import output as output_module
from penumbra.engine import schema


class FarmError(Exception):
    """A request the farm refuses.

    The error carries its HTTP status and a message a person can read.
    """

    status = 400

    def __init__(self, message: str):
        super().__init__(message)
        self.message = message


class NotFound(FarmError):
    """The thing a request names does not exist."""

    status = 404


class Conflict(FarmError):
    """A request that makes no sense in the farm's state."""

    status = 409


def refuse_other_version(host: str, version: str) -> None:
    """Refuses the agent of a host if it is of another version than the
    engine.

    Raises:
        Conflict: The versions differ. The message names both.
    """
    if version != penumbra.__version__:
        raise Conflict(
            f"the agent of {host} is penumbra {version}, the engine penumbra"
            f" {penumbra.__version__}: run the engine's version"
        )


class Invalid(FarmError):
    """A request that contradicts itself, such as two tasks of one name."""

    status = 422


@dataclasses.dataclass(frozen=True)
class EventRow:
    """An event of the engine, as the stream of output reads it."""

    # Events count up, so a higher id is a later event.
    id: int
    time: float
    job: int | None
    task: str | None
    host: str | None
    text: str


@dataclasses.dataclass(frozen=True)
class OutputSource:
    """An invocation whose output the stream of output reads."""

    invocation: int
    job: int
    task: str
    host: str
    running: bool


def job_state(states: Sequence[models.TaskState]) -> models.JobState:
    """Returns a job's state, from the states of its tasks.

    A job has no state of its own in the database. The first rule that holds
    decides:

    1. running, when a task runs;
    2. queued, when a task waits;
    3. completed, when every task completed;
    4. failed, when a task failed or was cancelled;
    5. stopped, otherwise.
    """
    counts = collections.Counter(states)
    if counts[models.TaskState.RUNNING]:
        return models.JobState.RUNNING
    if counts[models.TaskState.QUEUED]:
        return models.JobState.QUEUED
    if counts[models.TaskState.COMPLETED] == len(states):
        return models.JobState.COMPLETED
    if counts[models.TaskState.FAILED] or counts[models.TaskState.CANCELLED]:
        return models.JobState.FAILED
    return models.JobState.STOPPED


def tasks_of(job: models.JobSubmission) -> list[dict[str, object]]:
    """Returns the columns of a submitted job's tasks.

    A render job gives its tasks. Any other kind of job has one task, named
    after the kind, with no frames and no run directory of its own. Its
    columns hold 0, 0 and 1, and an empty directory (penumbra.engine.schema).
    """
    if job.kind == models.JobKind.RENDER:
        return [
            {
                "name": task.name,
                "first": task.first,
                "last": task.last,
                "step": task.step,
                "directory": task.directory,
            }
            for task in job.tasks
        ]
    return [
        {
            "name": str(job.kind),
            "first": 0,
            "last": 0,
            "step": 1,
            "directory": "",
        }
    ]


def arguments_of(job: sa.Row, task: sa.Row, earlier: int) -> list[str]:
    """Returns the arguments of umbra that run a task of a job.

    Args:
        job: The job's row.
        task: The task's row.
        earlier: The invocations that the task had before this one.

    An encode passes --overwrite from its second invocation on, so that a
    task that goes on encodes every movie again. Its submission was refused
    if a movie existed, unless it gave --overwrite, and while another encode
    of the same movies was in the queue (Farm._refuse_busy_movies). So a
    movie there is the task's own
    (docs/adr/0099-a-movie-has-one-name-and-an-encode-runs-on-a-farm.md).
    Every earlier invocation counts, also a lost one and a fault, since
    umbra may have run in it and written movies.
    """
    if job.kind == models.JobKind.ENCODE:
        return frames.encode_arguments(
            job.scene,
            job.root,
            job.settings,
            job.layer,
            job.overwrite == 1 or earlier > 0,
        )
    if job.kind == models.JobKind.DENOISE:
        return frames.denoise_arguments(
            job.scene,
            job.root,
            job.settings,
            job.device_kind,
            job.frames,
            job.overwrite == 1,
        )
    return frames.render_arguments(
        job.scene,
        job.root,
        job.settings,
        job.device_kind,
        task.first,
        task.last,
        task.step,
    )


def kind_text(kind: models.JobKind) -> str:
    """Returns how an event names a job of one task by its kind: ``a
    denoise`` or ``an encode``."""
    return f"{"an" if kind == models.JobKind.ENCODE else "a"} {kind}"


def describe(scene: str, settings: str | None, root: str) -> str:
    """Returns how a message names a job's scene, settings and root."""
    named = (
        "the stage's settings" if settings is None else f"settings {settings}"
    )
    return f"{scene}, {named} and root {root}"


def task_reference(job: int, task: str) -> str:
    """Returns how the command line names a task: ``<job>/<task>``."""
    return f"{job}/{task}"


def json_of(value: pydantic.BaseModel | None) -> str | None:
    """Returns a model as the JSON that a column of text keeps, or None."""
    return None if value is None else value.model_dump_json()


def model_of[T: pydantic.BaseModel](
    kind: type[T], text: str | None
) -> T | None:
    """Returns the model that a column of text keeps as JSON.

    None when the column is null, or holds JSON that this release does not
    read, as one that another release wrote may be. The host then shows it as
    unknown, and its agent's next description replaces it.
    """
    if text is None:
        return None
    try:
        return kind.model_validate_json(text)
    except pydantic.ValidationError:
        return None


def host_counts(hosts: Sequence[models.HostView]) -> models.HostCounts:
    """Counts the hosts: offline, or else by their state."""
    states = collections.Counter(
        one.state if one.online else None for one in hosts
    )
    return models.HostCounts(
        total=len(hosts),
        enabled=states[models.HostState.ENABLED],
        disabled=states[models.HostState.DISABLED],
        quarantined=states[models.HostState.QUARANTINED],
        offline=states[None],
    )


def gpu_groups(gpus: Iterable[models.Gpu]) -> list[models.GpuGroup]:
    """Groups GPUs by product, memory and reason: the largest group first,
    and groups of one count in the order in which they first come."""
    counts = collections.Counter(
        (gpu.product, gpu.memory_bytes, gpu.reason) for gpu in gpus
    )
    return [
        models.GpuGroup(
            product=product, memory_bytes=size, count=count, reason=reason
        )
        for (product, size, reason), count in counts.most_common()
    ]


def device_totals(hosts: Sequence[models.HostView]) -> models.DeviceTotals:
    """Adds up the devices of the hosts that are not offline.

    A host whose agent has not sent its devices adds none, and is named.
    """
    counted = [one for one in hosts if one.online]
    described = [one.devices for one in counted if one.devices is not None]
    nodes = [node for devices in described for node in devices.cpus]
    gpus = [gpu for devices in described for gpu in devices.gpus]
    return models.DeviceTotals(
        hosts=len(counted),
        cpu_nodes=len(nodes),
        cores=sum(node.cores for node in nodes),
        memory_bytes=sum(node.memory_bytes for node in nodes),
        gpus=gpu_groups(gpu for gpu in gpus if gpu.usable),
        unusable=gpu_groups(gpu for gpu in gpus if not gpu.usable),
        unknown=[one.name for one in counted if one.devices is None],
    )


ACTIVE = tuple(str(state) for state in models.ACTIVE_TASK_STATES)


class Farm:
    """The engine's state and what changes it."""

    def __init__(
        self,
        database: sa.Engine,
        configuration: config_module.EngineConfig,
        output: output_module.Output,
        clock: Callable[[], float] = time.time,
    ):
        """Makes the farm over a migrated database.

        Args:
            database: The engine's database, migrated.
            configuration: The engine's configuration.
            output: The invocations' output files.
            clock: The time, in seconds since the epoch. The tests give a
                clock that they move by hand.
        """
        self._db = database
        self._config = configuration
        self._output = output
        self._clock = clock
        self._lock = threading.Lock()
        self._started = clock()

    @property
    def output(self) -> output_module.Output:
        """The invocations' output files."""
        return self._output

    def now(self) -> float:
        """Returns the farm's time, in seconds since the epoch."""
        return self._clock()

    # The public API: the calls of the command line and of any client.

    def farm(self) -> models.Farm:
        """Returns the farm's version, current image and mounts."""
        return models.Farm(
            version=penumbra.__version__,
            image=self._config.image,
            mounts=list(self._config.mounts),
        )

    def view(self) -> models.FarmView:
        """Returns the farm as a whole: the engine, the totals of the hosts,
        and the hosts.

        The view names the database by its kind alone, and never by its URL,
        which may hold a password.
        """
        hosts = self.hosts()
        return models.FarmView(
            version=penumbra.__version__,
            commit=penumbra.__commit__,
            started=self._started,
            now=self._clock(),
            image=self._config.image,
            mounts=list(self._config.mounts),
            database=database_module.kind(self._db),
            host_counts=host_counts(hosts),
            devices=device_totals(hosts),
            hosts=hosts,
        )

    def host_needs(self) -> models.HostNeeds:
        """Returns what a host needs to join the farm."""
        return models.HostNeeds(
            version=penumbra.__version__,
            image=penumbra.image(),
            mounts=list(self._config.mounts),
            grace=self._config.grace,
        )

    def submit(self, job: models.JobSubmission) -> models.JobView:
        """Queues a resolved job, which its client has checked.

        A denoise job and an encode job get their one task here.

        Raises:
            Invalid: Two of its tasks share a name or a run directory.
            Conflict: A run directory of its tasks belongs to a job still in
                the queue. The message names that job. Or an encode job of
                the same movies is still in the queue. Or the job that it
                follows is unknown, of another scene, settings or root, or
                ended without completing.
        """
        tasks = tasks_of(job)
        names = [task["name"] for task in tasks]
        directories = [task["directory"] for task in tasks if task["directory"]]
        if len(set(names)) != len(names):
            raise Invalid("two tasks of the job have the same name")
        if len(set(directories)) != len(directories):
            raise Invalid("two tasks of the job have the same run directory")
        with self._lock, self._db.begin() as c:
            self._refuse_busy_directories(c, directories)
            self._refuse_busy_movies(c, job)
            self._refuse_after(c, job)
            now = self._clock()
            job_id = c.execute(
                schema.jobs.insert().values(
                    name=job.name,
                    user=job.user,
                    scene=job.scene,
                    settings=job.settings,
                    root=job.root,
                    image=job.image,
                    kind=job.kind,
                    after_job=job.after,
                    frames=job.frames,
                    overwrite=int(job.overwrite),
                    layer=job.layer,
                    device_kind=job.device_kind,
                    submitted=now,
                    finished=None,
                )
            ).inserted_primary_key[0]
            c.execute(
                schema.tasks.insert(),
                [
                    {
                        "job_id": job_id,
                        "position": position,
                        **task,
                        "state": models.TaskState.QUEUED,
                        "front": 0,
                        "attempts": 0,
                        "stop": 0,
                        "reason": None,
                    }
                    for position, task in enumerate(tasks)
                ],
            )
            self._event(
                c,
                f"job {job_id} '{job.name}' of {job.user} queued:"
                + (
                    f" {len(tasks)} tasks"
                    if job.kind == models.JobKind.RENDER
                    else f" {kind_text(job.kind)}"
                )
                + ("" if job.after is None else f", after job {job.after}"),
                job=job_id,
            )
            return self._job_view(c, self._job_row(c, job_id))

    def jobs(self) -> list[models.JobView]:
        """Returns the jobs the engine keeps, oldest first."""
        with self._db.connect() as c:
            rows = c.execute(
                schema.jobs.select().order_by(schema.jobs.c.id)
            ).all()
            return [self._job_view(c, row) for row in rows]

    def job(self, job_id: int) -> models.JobDetail:
        """Returns a job with its tasks.

        Raises:
            NotFound: The engine keeps no such job.
        """
        with self._db.connect() as c:
            row = self._job_row(c, job_id)
            view = self._job_view(c, row)
            tasks = [
                self._task_view(c, task)
                for task in c.execute(
                    schema.tasks.select()
                    .where(schema.tasks.c.job_id == job_id)
                    .order_by(schema.tasks.c.position)
                ).all()
            ]
            return models.JobDetail(**view.model_dump(), task_list=tasks)

    def task(self, job_id: int, name: str) -> models.TaskView:
        """Returns a task of a job.

        Raises:
            NotFound: The engine keeps no such job or task.
        """
        with self._db.connect() as c:
            return self._task_view(c, self._task_row(c, job_id, name))

    def stop_job(self, job_id: int) -> models.JobView:
        """Stops a job, and the jobs that follow it.

        The queued tasks leave the queue. The running tasks stop once their
        agents hear of it, at their next heartbeat. The job that the method
        returns may thus still be running. The jobs that follow it stop in the
        same way, also when the job itself has ended, and those that follow
        them in turn.

        Raises:
            NotFound: The engine keeps no such job.
            Conflict: No task of it, nor of a job that follows it, is queued
                or running.
        """
        with self._lock, self._db.begin() as c:
            row = self._job_row(c, job_id)
            active = self._active_tasks(c, job_id)
            for task in active:
                self._stop(c, task)
            followers = self._stop_followers(c, job_id)
            if not active and not followers:
                state = self._job_view(c, row).state
                raise Conflict(f"job {job_id} is {state}: nothing to stop")
            if active:
                self._event(c, f"job {job_id} stopped", job=job_id)
                self._update_finished(c, job_id)
            return self._job_view(c, row)

    def stop_task(self, job_id: int, name: str) -> models.TaskView:
        """Stops a task, as stop_job stops each task of a job.

        Raises:
            NotFound: The engine keeps no such job or task.
            Conflict: The task is neither queued nor running.
        """
        with self._lock, self._db.begin() as c:
            task = self._task_row(c, job_id, name)
            if task.state not in ACTIVE:
                raise Conflict(
                    f"task {task_reference(job_id, name)} is {task.state}:"
                    " nothing to stop"
                )
            self._stop(c, task)
            self._event(
                c,
                f"task {task_reference(job_id, name)} stopped",
                job=job_id,
                task=name,
            )
            self._update_finished(c, job_id)
            return self._task_view(c, self._task_row(c, job_id, name))

    def invocations(
        self, job_id: int, name: str | None = None
    ) -> list[models.InvocationView]:
        """Returns the invocations of a job, or of one of its tasks.

        The invocations come in the order they started.

        Raises:
            NotFound: The engine keeps no such job or task.
        """
        with self._db.connect() as c:
            self._job_row(c, job_id)
            query = self._invocations_query().where(
                schema.tasks.c.job_id == job_id
            )
            if name is not None:
                self._task_row(c, job_id, name)
                query = query.where(schema.tasks.c.name == name)
            return [self._invocation_view(row) for row in c.execute(query)]

    def invocation(self, invocation: int) -> models.InvocationView:
        """Returns an invocation.

        Raises:
            NotFound: The engine keeps no such invocation.
        """
        with self._db.connect() as c:
            row = c.execute(
                self._invocations_query().where(
                    schema.invocations.c.id == invocation
                )
            ).first()
            if row is None:
                raise NotFound(f"no invocation {invocation}")
            return self._invocation_view(row)

    def hosts(self) -> list[models.HostView]:
        """Returns the hosts that introduced themselves, by name."""
        with self._db.connect() as c:
            rows = c.execute(
                schema.hosts.select().order_by(schema.hosts.c.name)
            ).all()
            return [self._host_view(c, row) for row in rows]

    def disable(self, name: str) -> models.HostView:
        """Takes a host out of the farm.

        The host takes no more tasks. The task it runs goes on to its end.

        Raises:
            NotFound: No such host introduced itself.
            Conflict: It is disabled already.
        """
        with self._lock, self._db.begin() as c:
            host = self._host_row(c, name)
            if host.state == models.HostState.DISABLED:
                raise Conflict(f"host {name} is disabled already")
            c.execute(
                schema.hosts.update()
                .where(schema.hosts.c.id == host.id)
                .values(state=models.HostState.DISABLED)
            )
            self._event(c, f"host {name} disabled", host=name)
            return self._host_view(c, self._host_row(c, name))

    def enable(self, name: str) -> models.HostView:
        """Puts a host back in the farm, out of quarantine too.

        The host's count of faults goes back to 0.

        Raises:
            NotFound: No such host introduced itself.
            Conflict: It is enabled already.
        """
        with self._lock, self._db.begin() as c:
            host = self._host_row(c, name)
            if host.state == models.HostState.ENABLED:
                raise Conflict(f"host {name} is enabled already")
            c.execute(
                schema.hosts.update()
                .where(schema.hosts.c.id == host.id)
                .values(state=models.HostState.ENABLED, faults=0, reason=None)
            )
            self._event(c, f"host {name} enabled", host=name)
            return self._host_view(c, self._host_row(c, name))

    def set_destination(self, name: str, destination: str) -> models.HostView:
        """Records how ``ssh`` reaches a host, for ``penumbra host sync``.

        Raises:
            NotFound: No such host introduced itself.
        """
        with self._lock, self._db.begin() as c:
            host = self._host_row(c, name)
            c.execute(
                schema.hosts.update()
                .where(schema.hosts.c.id == host.id)
                .values(destination=destination)
            )
            return self._host_view(c, self._host_row(c, name))

    # The reads of the stream of output.

    def last_event(self) -> int:
        """Returns the id of the newest event; 0 when there is none."""
        with self._db.connect() as c:
            return (
                c.execute(sa.func.max(schema.events.c.id).select()).scalar()
                or 0
            )

    def events_after(
        self, after: int, jobs: Iterable[int] | None
    ) -> list[EventRow]:
        """Returns the events after an id, of some jobs or of the farm.

        Args:
            after: The id of the last event seen.
            jobs: The jobs whose events are wanted; None for every event.
        """
        query = (
            schema.events.select()
            .where(schema.events.c.id > after)
            .order_by(schema.events.c.id)
        )
        if jobs is not None:
            query = query.where(schema.events.c.job_id.in_(list(jobs)))
        with self._db.connect() as c:
            return [
                EventRow(r.id, r.time, r.job_id, r.task, r.host, r.text)
                for r in c.execute(query)
            ]

    def output_sources(self, jobs: Iterable[int] | None) -> list[OutputSource]:
        """Returns the invocations whose output the stream has to look at.

        They are those that run, and those that ended less than L ago. The
        stream may not have read the last lines of the latter yet.

        Args:
            jobs: The jobs whose invocations are wanted; None for the farm.
        """
        since = self._clock() - self._config.loss
        query = self._invocations_query().where(
            sa.or_(
                schema.invocations.c.ended.is_(None),
                schema.invocations.c.ended >= since,
            )
        )
        if jobs is not None:
            query = query.where(schema.tasks.c.job_id.in_(list(jobs)))
        with self._db.connect() as c:
            return [
                OutputSource(
                    invocation=row.id,
                    job=row.job_id,
                    task=row.task,
                    host=row.host,
                    running=row.state == models.InvocationState.RUNNING,
                )
                for row in c.execute(query)
            ]

    # The agents' API.

    def introduce(self, introduction: models.Introduction) -> models.Welcome:
        """Records a host whose agent starts, or starts again.

        A host that the engine knows keeps its state, so one that was
        disabled or quarantined stays so.

        Returns:
            The farm's times and mounts, which the agent follows, and its
            image, in which the agent asks umbra for the host's GPUs.

        Raises:
            Conflict: The agent is of another version than the engine.
        """
        refuse_other_version(introduction.host, introduction.version)
        with self._lock, self._db.begin() as c:
            host = c.execute(
                schema.hosts.select().where(
                    schema.hosts.c.name == introduction.host
                )
            ).first()
            values = {
                "cpus": introduction.cpus,
                "gpus": introduction.gpus,
                "memory": introduction.memory,
                "version": introduction.version,
                "last_seen": self._clock(),
                "system": json_of(introduction.system),
            }
            if introduction.devices is not None:
                values["devices"] = json_of(introduction.devices)
            if host is None:
                c.execute(
                    schema.hosts.insert().values(
                        name=introduction.host,
                        state=models.HostState.ENABLED,
                        reason=None,
                        faults=0,
                        missing="",
                        **values,
                    )
                )
                self._event(
                    c,
                    f"host {introduction.host} joined",
                    host=introduction.host,
                )
            else:
                c.execute(
                    schema.hosts.update()
                    .where(schema.hosts.c.id == host.id)
                    .values(**values)
                )
        return models.Welcome(
            heartbeat=self._config.heartbeat,
            fence=self._config.fence,
            grace=self._config.grace,
            mounts=list(self._config.mounts),
            image=self._config.image,
        )

    def heartbeat(self, beat: models.Heartbeat) -> models.HeartbeatAnswer:
        """Records an agent's heartbeat and its invocation's new output.

        The heartbeat also gives the count of the host's GPUs, once umbra has
        said it.
        An invocation that the host says it does not have ends as lost. The
        answer carries what the engine wants of the agent. It says whether to
        stop the invocation, how many lines of its output the engine holds,
        which invocation the engine counts on the host, and which images to
        keep: those of the jobs that have not finished.

        Raises:
            NotFound: The host has not introduced itself.
            Conflict: The host's agent introduced itself to an engine of
                another version, and has to introduce itself again.
        """
        with self._lock, self._db.begin() as c:
            host = self._host_row(c, beat.host)
            refuse_other_version(host.name, host.version)
            c.execute(
                schema.hosts.update()
                .where(schema.hosts.c.id == host.id)
                .values(
                    last_seen=self._clock(),
                    missing=",".join(beat.missing),
                    gpus=host.gpus if beat.gpus is None else beat.gpus,
                    devices=(
                        host.devices
                        if beat.devices is None
                        else json_of(beat.devices)
                    ),
                )
            )
            stop, lines = False, 0
            if beat.invocation is not None:
                stop, lines = self._beat_invocation(c, host.id, beat)
            running = self._running_on(c, host.id)
            if running is not None and running.id == beat.absent:
                self._lose(
                    c, running.id, f"{host.name} does not have its invocation"
                )
                running = None
            images = c.execute(
                sa.select(schema.jobs.c.image)
                .distinct()
                .where(schema.jobs.c.finished.is_(None))
                .order_by(schema.jobs.c.image)
            ).scalars()
            return models.HeartbeatAnswer(
                stop=stop,
                running=None if running is None else running.id,
                lines=lines,
                images=list(images),
            )

    def take(self, name: str) -> models.Assignment | None:
        """Hands a host the first task of the queue that it can render.

        Returns:
            The invocation to run. None when the host is disabled,
            quarantined, lacks a mount or runs a task already, or when the
            queue holds no task for a host of its devices.

        Raises:
            NotFound: The host has not introduced itself.
            Conflict: The host's agent introduced itself to an engine of
                another version.
        """
        with self._lock, self._db.begin() as c:
            host = self._host_row(c, name)
            refuse_other_version(host.name, host.version)
            if host.state != models.HostState.ENABLED or host.missing:
                return None
            if self._running_on(c, host.id) is not None:
                return None
            task = self._next_task(c, host)
            if task is None:
                return None
            job = self._job_row(c, task.job_id)
            earlier = c.execute(
                sa.select(sa.func.count())
                .select_from(schema.invocations)
                .where(schema.invocations.c.task_id == task.id)
            ).scalar_one()
            invocation = c.execute(
                schema.invocations.insert().values(
                    task_id=task.id,
                    host_id=host.id,
                    state=models.InvocationState.RUNNING,
                    started=self._clock(),
                    ended=None,
                    exit_status=None,
                    fault=None,
                )
            ).inserted_primary_key[0]
            self._set_task(c, task.id, state=models.TaskState.RUNNING, front=0)
            self._event(
                c,
                f"task {task_reference(task.job_id, task.name)} started on"
                f" {name}, invocation {invocation}",
                job=task.job_id,
                task=task.name,
                host=name,
            )
            return models.Assignment(
                invocation=invocation,
                job=task.job_id,
                task=task.name,
                image=job.image,
                device_kind=models.DeviceKind(job.device_kind),
                arguments=arguments_of(job, task, earlier),
            )

    def _next_task(self, c: sa.Connection, host: sa.Row) -> sa.Row | None:
        """Returns the queued task that a host takes next, if there is one.

        A host with a GPU takes the tasks of GPU jobs first. One without takes
        none of them. No host takes the task of a job that follows a job that
        has not finished. A job followed that finished without completing
        leaves no task queued after it (_end_followers), and one that the
        engine forgot had finished.
        """
        on_gpus = schema.jobs.c.device_kind == models.DeviceKind.GPU
        followed = schema.jobs.alias("followed")
        query = (
            sa.select(schema.tasks)
            .join(schema.jobs)
            .outerjoin(followed, schema.jobs.c.after_job == followed.c.id)
            .where(
                schema.tasks.c.state == models.TaskState.QUEUED,
                sa.or_(
                    followed.c.id.is_(None), followed.c.finished.is_not(None)
                ),
            )
            .order_by(
                sa.case((on_gpus, 0), else_=1),
                schema.jobs.c.id,
                schema.tasks.c.front.desc(),
                schema.tasks.c.position,
            )
            .limit(1)
        )
        if host.gpus == 0:
            query = query.where(sa.not_(on_gpus))
        return c.execute(query).first()

    def report(self, report: models.Report) -> models.Acknowledgement:
        """Records how an invocation ended, and decides its task's state.

        Some reports change nothing: those of an invocation that ended
        already, by a loss or an earlier report, or that the engine no longer
        keeps. The engine acknowledges them all the same, so that the agent
        can remove the container.

        Raises:
            NotFound: The host has not introduced itself.
        """
        with self._lock, self._db.begin() as c:
            host = self._host_row(c, report.host)
            invocation = c.execute(
                schema.invocations.select().where(
                    schema.invocations.c.id == report.invocation,
                    schema.invocations.c.host_id == host.id,
                )
            ).first()
            if (
                invocation is None
                or invocation.state != models.InvocationState.RUNNING
            ):
                return models.Acknowledgement()
            task = c.execute(
                schema.tasks.select().where(
                    schema.tasks.c.id == invocation.task_id
                )
            ).one()
            if report.fault is not None or report.exit_status is None:
                self._fault(c, host, invocation.id, task, report.fault)
            else:
                self._exit(c, host, invocation.id, task, report.exit_status)
                if report.started:
                    self._clear_faults(c, host)
            self._update_finished(c, task.job_id)
            return models.Acknowledgement()

    def goodbye(self, name: str) -> None:
        """Records that a host's agent stopped.

        The host is offline at once, without the wait of L. If the agent
        left an invocation running, the next sweep takes it as lost.

        Raises:
            NotFound: The host has not introduced itself.
        """
        with self._lock, self._db.begin() as c:
            host = self._host_row(c, name)
            c.execute(
                schema.hosts.update()
                .where(schema.hosts.c.id == host.id)
                .values(last_seen=self._clock() - self._config.loss - 1)
            )
            self._event(c, f"host {name} left", host=name)

    # Time.

    def sweep(self) -> None:
        """Does what is due by time alone, with no request to cause it.

        The sweep queues again the tasks whose host was silent for more than
        L. It forgets the jobs that finished longer ago than the retention
        period.
        """
        with self._lock, self._db.begin() as c:
            self._lose_silent(c)
            self._forget(c)

    # The helpers of the methods above.

    def _event(
        self,
        c: sa.Connection,
        text: str,
        job: int | None = None,
        task: str | None = None,
        host: str | None = None,
    ) -> None:
        """Records an event, a line that ``penumbra log -f`` shows.

        Args:
            c: The transaction.
            text: The line.
            job: The job that the event is about, if any.
            task: The name of the task, if any.
            host: The host, if any.
        """
        c.execute(
            schema.events.insert().values(
                time=self._clock(), job_id=job, task=task, host=host, text=text
            )
        )

    def _refuse_busy_directories(
        self, c: sa.Connection, directories: Sequence[str]
    ) -> None:
        """Refuses run directories that a queued or running task has.

        Two tasks that render into one run directory would spoil each other's
        files.

        Raises:
            Conflict: A run directory is taken. The message names the jobs
                that have it.
        """
        busy = c.execute(
            sa.select(schema.tasks.c.directory, schema.tasks.c.job_id)
            .where(
                schema.tasks.c.directory.in_(directories),
                schema.tasks.c.state.in_(ACTIVE),
            )
            .order_by(schema.tasks.c.job_id, schema.tasks.c.position)
        ).all()
        if busy:
            jobs = sorted({row.job_id for row in busy})
            raise Conflict(
                f"the run directory '{busy[0].directory}'"
                + (f" and {len(busy) - 1} more" if len(busy) > 1 else "")
                + " belong to "
                + ", ".join(f"job {job}" for job in jobs)
                + ", still in the queue: stop it, or wait for it to end"
            )

    def _refuse_busy_movies(
        self, c: sa.Connection, job: models.JobSubmission
    ) -> None:
        """Refuses an encode job of the movies of an encode still in the queue.

        Two encode jobs of one scene, settings and root write the same movies.
        The tries of an encode task after its first replace the movies that
        are there, as the task's own (arguments_of). So the engine keeps one
        such job in the queue at a time.

        Raises:
            Conflict: An encode job of the same scene, settings and root has a
                queued or running task. The message names it.
        """
        if job.kind != models.JobKind.ENCODE:
            return
        settings = schema.jobs.c.settings
        busy = c.execute(
            sa.select(schema.jobs.c.id)
            .join(schema.tasks)
            .where(
                schema.jobs.c.kind == models.JobKind.ENCODE,
                schema.jobs.c.scene == job.scene,
                schema.jobs.c.root == job.root,
                (
                    settings.is_(None)
                    if job.settings is None
                    else settings == job.settings
                ),
                schema.tasks.c.state.in_(ACTIVE),
            )
            .order_by(schema.jobs.c.id)
            .limit(1)
        ).scalar()
        if busy is not None:
            raise Conflict(
                f"job {busy} encodes the movies of"
                f" {describe(job.scene, job.settings, job.root)}, still in the"
                " queue: stop it, or wait for it to end"
            )

    def _refuse_after(
        self, c: sa.Connection, job: models.JobSubmission
    ) -> None:
        """Refuses a job that cannot follow the job that it names.

        A job follows only a job that the engine keeps, of the same scene,
        settings and root, since it works on that job's frames. It never
        follows one that ended without completing, since it would never run.

        Raises:
            Conflict: The job cannot follow it. The message says why.
        """
        if job.after is None:
            return
        row = c.execute(
            schema.jobs.select().where(schema.jobs.c.id == job.after)
        ).first()
        if row is None:
            raise Conflict(
                f"no job {job.after} to follow: the engine does not know it"
            )
        if (row.scene, row.settings, row.root) != (
            job.scene,
            job.settings,
            job.root,
        ):
            followed = describe(row.scene, row.settings, row.root)
            this = describe(job.scene, job.settings, job.root)
            raise Conflict(
                f"job {job.after} is of {followed}, and this job of {this}: a"
                " job follows only a job of the same scene, settings and root"
            )
        state = self._job_state(c, row.id)
        if row.finished is not None and state != models.JobState.COMPLETED:
            raise Conflict(
                f"job {job.after} is {state}, so a job after it would never"
                " run: submit it again, or submit this job without after to"
                " work on the frames on disk"
            )

    def _job_row(self, c: sa.Connection, job_id: int) -> sa.Row:
        """Returns a job's row, or raises NotFound."""
        row = c.execute(
            schema.jobs.select().where(schema.jobs.c.id == job_id)
        ).first()
        if row is None:
            raise NotFound(f"no job {job_id}")
        return row

    def _task_row(self, c: sa.Connection, job_id: int, name: str) -> sa.Row:
        """Returns a task's row, or raises NotFound."""
        self._job_row(c, job_id)
        row = c.execute(
            schema.tasks.select().where(
                schema.tasks.c.job_id == job_id, schema.tasks.c.name == name
            )
        ).first()
        if row is None:
            raise NotFound(f"job {job_id} has no task {name}")
        return row

    def _host_row(self, c: sa.Connection, name: str) -> sa.Row:
        """Returns a host's row, or raises NotFound."""
        row = c.execute(
            schema.hosts.select().where(schema.hosts.c.name == name)
        ).first()
        if row is None:
            raise NotFound(f"no host {name}")
        return row

    def _set_task(self, c: sa.Connection, task_id: int, **values) -> None:
        """Changes a task's columns."""
        c.execute(
            schema.tasks.update()
            .where(schema.tasks.c.id == task_id)
            .values(**values)
        )

    def _end_invocation(
        self, c: sa.Connection, invocation: int, **values
    ) -> None:
        """Ends an invocation, with its final columns."""
        c.execute(
            schema.invocations.update()
            .where(schema.invocations.c.id == invocation)
            .values(ended=self._clock(), **values)
        )

    def _running_on(self, c: sa.Connection, host_id: int) -> sa.Row | None:
        """Returns the invocation a host runs, if any."""
        return c.execute(
            schema.invocations.select().where(
                schema.invocations.c.host_id == host_id,
                schema.invocations.c.state == models.InvocationState.RUNNING,
            )
        ).first()

    def _stop(self, c: sa.Connection, task: sa.Row) -> None:
        """Stops a task that is queued or running.

        A queued task leaves the queue. A running task gets a mark, which its
        agent hears of in the answer to its next heartbeat.
        """
        if task.state == models.TaskState.QUEUED:
            self._set_task(c, task.id, state=models.TaskState.STOPPED, stop=1)
        else:
            self._set_task(c, task.id, stop=1)

    def _update_finished(self, c: sa.Connection, job_id: int) -> None:
        """Notes the time when a job finished, if no task of it is active."""
        active = c.execute(
            sa.select(sa.func.count())
            .select_from(schema.tasks)
            .where(
                schema.tasks.c.job_id == job_id,
                schema.tasks.c.state.in_(ACTIVE),
            )
        ).scalar()
        if active != 0:
            return
        ended = c.execute(
            schema.jobs.update()
            .where(
                schema.jobs.c.id == job_id,
                schema.jobs.c.finished.is_(None),
            )
            .values(finished=self._clock())
        ).rowcount
        if ended:
            state = self._job_state(c, job_id)
            if state != models.JobState.COMPLETED:
                self._end_followers(c, job_id, state)

    def _active_tasks(self, c: sa.Connection, job_id: int) -> list[sa.Row]:
        """Returns the tasks of a job that are queued or running."""
        return c.execute(
            schema.tasks.select().where(
                schema.tasks.c.job_id == job_id,
                schema.tasks.c.state.in_(ACTIVE),
            )
        ).all()

    def _stop_followers(self, c: sa.Connection, job_id: int) -> int:
        """Stops the jobs that follow a job, and those that follow them.

        A queued task of theirs leaves the queue, with the reason. A running
        one gets the mark of a stop, as _stop gives it.

        Returns:
            How many jobs it stopped.
        """
        stopped = 0
        reason = f"job {job_id}, which it follows, was stopped"
        followers = c.execute(
            sa.select(schema.jobs.c.id)
            .where(schema.jobs.c.after_job == job_id)
            .order_by(schema.jobs.c.id)
        ).scalars()
        for follower in list(followers):
            active = self._active_tasks(c, follower)
            for task in active:
                self._stop(c, task)
                if task.state == models.TaskState.QUEUED:
                    self._set_task(c, task.id, reason=reason)
            if active:
                stopped += 1
                self._event(
                    c, f"job {follower} stopped: {reason}", job=follower
                )
            stopped += self._stop_followers(c, follower)
            self._update_finished(c, follower)
        return stopped

    def _end_followers(
        self, c: sa.Connection, job_id: int, state: models.JobState
    ) -> None:
        """Ends the jobs that follow a job that did not complete, without
        running them.

        A job followed that is stopped leaves them stopped. One that failed
        leaves them failed. Their queued tasks take that state, with the
        reason. Each job so ended ends the jobs that follow it in turn.

        Args:
            c: The transaction.
            job_id: The job followed.
            state: Its state, stopped or failed.
        """
        if state == models.JobState.STOPPED:
            task_state, why = models.TaskState.STOPPED, "was stopped"
        elif models.TaskState.FAILED in self._task_states(c, job_id):
            task_state, why = models.TaskState.FAILED, "failed"
        else:
            task_state, why = models.TaskState.FAILED, "had a task cancelled"
        reason = f"job {job_id}, which it follows, {why}"
        followers = c.execute(
            sa.select(schema.jobs.c.id)
            .where(schema.jobs.c.after_job == job_id)
            .order_by(schema.jobs.c.id)
        ).scalars()
        for follower in list(followers):
            ended = c.execute(
                schema.tasks.update()
                .where(
                    schema.tasks.c.job_id == follower,
                    schema.tasks.c.state == models.TaskState.QUEUED,
                )
                .values(
                    state=task_state,
                    stop=int(task_state == models.TaskState.STOPPED),
                    reason=reason,
                )
            ).rowcount
            if ended:
                self._event(
                    c, f"job {follower} {task_state}: {reason}", job=follower
                )
                self._update_finished(c, follower)

    def _beat_invocation(
        self, c: sa.Connection, host_id: int, beat: models.Heartbeat
    ) -> tuple[bool, int]:
        """Records the output of a heartbeat's invocation.

        Returns:
            Whether the invocation has to stop, and how many lines of its
            output the engine holds. It has to stop if someone stopped its
            task, if the engine does not know it, or if it has ended for the
            engine. The last happens when the host was lost and comes back:
            its task may run on another host by now.
        """
        invocation = c.execute(
            schema.invocations.select().where(
                schema.invocations.c.id == beat.invocation,
                schema.invocations.c.host_id == host_id,
            )
        ).first()
        if invocation is None:
            return True, 0
        self._output.append(invocation.id, beat.output)
        lines = self._output.lines(invocation.id)
        if invocation.state != models.InvocationState.RUNNING:
            return True, lines
        stop = c.execute(
            sa.select(schema.tasks.c.stop).where(
                schema.tasks.c.id == invocation.task_id
            )
        ).scalar()
        return bool(stop), lines

    def _fault(
        self,
        c: sa.Connection,
        host: sa.Row,
        invocation: int,
        task: sa.Row,
        fault: str | None,
    ) -> None:
        """Records an invocation that a fault of its host ended.

        The task is queued again, first of its job, and no retry is counted.
        If someone stopped the task, it is stopped instead. The host is
        quarantined at its K-th fault in a row.
        """
        fault = fault or "the agent reported no exit status"
        self._end_invocation(
            c, invocation, state=models.InvocationState.FAULTED, fault=fault
        )
        reference = task_reference(task.job_id, task.name)
        if task.stop:
            self._set_task(c, task.id, state=models.TaskState.STOPPED)
        else:
            self._set_task(c, task.id, state=models.TaskState.QUEUED, front=1)
        faults = host.faults + 1
        values: dict[str, object] = {"faults": faults}
        self._event(
            c,
            f"task {reference} faulted on {host.name}: {fault}",
            job=task.job_id,
            task=task.name,
            host=host.name,
        )
        if faults >= self._config.quarantine:
            values.update(state=models.HostState.QUARANTINED, reason=fault)
            self._event(
                c,
                f"host {host.name} quarantined after {faults} faults in a"
                f" row: {fault}; penumbra host enable {host.name} puts it"
                " back",
                host=host.name,
            )
        c.execute(
            schema.hosts.update()
            .where(schema.hosts.c.id == host.id)
            .values(**values)
        )

    def _exit(
        self,
        c: sa.Connection,
        host: sa.Row,
        invocation: int,
        task: sa.Row,
        status: int,
    ) -> None:
        """Records an exit status, which decides the state of its task."""
        self._end_invocation(
            c,
            invocation,
            state=models.InvocationState.EXITED,
            exit_status=status,
        )
        kind = c.execute(
            sa.select(schema.jobs.c.kind).where(schema.jobs.c.id == task.job_id)
        ).scalar_one()
        state, front, attempts, text = self._after_exit(
            task, status, models.JobKind(kind)
        )
        self._set_task(c, task.id, state=state, front=front, attempts=attempts)
        self._event(
            c,
            f"task {task_reference(task.job_id, task.name)} exited with"
            f" {status} on {host.name}: {text}",
            job=task.job_id,
            task=task.name,
            host=host.name,
        )

    def _clear_faults(self, c: sa.Connection, host: sa.Row) -> None:
        """Sets a host's count of faults back to 0, since umbra ran on it."""
        c.execute(
            schema.hosts.update()
            .where(schema.hosts.c.id == host.id)
            .values(faults=0)
        )

    def _after_exit(
        self, task: sa.Row, status: int, kind: models.JobKind
    ) -> tuple[models.TaskState, int, int, str]:
        """Returns what an invocation's exit status makes of its task.

        penumbra.exit_status explains the rules, which depend on the kind of
        the task's job.

        Returns:
            The task's state, front and attempts, as the table of tasks holds
            them, and the words of the event.
        """
        if status == exit_status.SUCCESS:
            return models.TaskState.COMPLETED, 0, task.attempts, "completed"
        if task.stop:
            return models.TaskState.STOPPED, 0, task.attempts, "stopped"
        if kind != models.JobKind.RENDER and status == exit_status.SUSPENDED:
            return models.TaskState.QUEUED, 1, task.attempts, "queued again"
        if status == exit_status.SUSPENDED:
            return (
                models.TaskState.QUEUED,
                1,
                task.attempts,
                "suspended, queued again first of its job",
            )
        if kind == models.JobKind.RENDER and status == exit_status.CANCELLED:
            return models.TaskState.CANCELLED, 0, task.attempts, "cancelled"
        if status == exit_status.USAGE:
            return (
                models.TaskState.FAILED,
                0,
                task.attempts,
                "failed, a usage error, which a retry repeats",
            )
        attempts = task.attempts + 1
        if attempts <= self._config.retries:
            return (
                models.TaskState.QUEUED,
                0,
                attempts,
                f"failed, queued again: retry {attempts} of"
                f" {self._config.retries}",
            )
        return (
            models.TaskState.FAILED,
            0,
            attempts,
            f"failed, after {self._config.retries} retries",
        )

    def _lose_silent(self, c: sa.Connection) -> None:
        """Ends as lost the invocations of hosts silent for more than L."""
        silent = self._clock() - self._config.loss
        lost = c.execute(
            sa.select(schema.invocations.c.id, schema.hosts.c.name)
            .join(schema.hosts)
            .where(
                schema.invocations.c.state == models.InvocationState.RUNNING,
                schema.hosts.c.last_seen < silent,
            )
        ).all()
        for row in lost:
            self._lose(
                c,
                row.id,
                f"{row.name} was silent for {self._config.loss:g} s",
            )

    def _lose(self, c: sa.Connection, invocation: int, why: str) -> None:
        """Ends a running invocation as lost.

        Its task is queued again, first of its job, and no retry is counted.
        If someone stopped the task, it is stopped instead.

        Args:
            c: The transaction.
            invocation: The invocation.
            why: Why it is lost, for the event.
        """
        row = c.execute(
            sa.select(
                schema.hosts.c.name.label("host"),
                schema.tasks.c.id.label("task_id"),
                schema.tasks.c.job_id,
                schema.tasks.c.name,
                schema.tasks.c.stop,
            )
            .select_from(schema.invocations)
            .join(schema.hosts)
            .join(schema.tasks)
            .where(schema.invocations.c.id == invocation)
        ).one()
        self._end_invocation(c, invocation, state=models.InvocationState.LOST)
        if row.stop:
            self._set_task(c, row.task_id, state=models.TaskState.STOPPED)
        else:
            self._set_task(
                c, row.task_id, state=models.TaskState.QUEUED, front=1
            )
        self._event(
            c,
            f"task {task_reference(row.job_id, row.name)} lost: {why}"
            + ("" if row.stop else "; queued again first of its job"),
            job=row.job_id,
            task=row.name,
            host=row.host,
        )
        self._update_finished(c, row.job_id)

    def _forget(self, c: sa.Connection) -> None:
        """Deletes the jobs that finished longer ago than the retention
        period.

        Their tasks, invocations, events and output go with them.
        """
        before = self._clock() - self._config.retention
        old = (
            c.execute(
                sa.select(schema.jobs.c.id).where(
                    schema.jobs.c.finished.is_not(None),
                    schema.jobs.c.finished < before,
                )
            )
            .scalars()
            .all()
        )
        if not old:
            return
        tasks = sa.select(schema.tasks.c.id).where(
            schema.tasks.c.job_id.in_(old)
        )
        invocations = (
            c.execute(
                sa.select(schema.invocations.c.id).where(
                    schema.invocations.c.task_id.in_(tasks)
                )
            )
            .scalars()
            .all()
        )
        c.execute(
            schema.invocations.delete().where(
                schema.invocations.c.task_id.in_(tasks)
            )
        )
        c.execute(schema.tasks.delete().where(schema.tasks.c.job_id.in_(old)))
        c.execute(schema.events.delete().where(schema.events.c.job_id.in_(old)))
        c.execute(schema.jobs.delete().where(schema.jobs.c.id.in_(old)))
        for invocation in invocations:
            self._output.delete(invocation)

    def _invocations_query(self) -> sa.Select:
        """Returns the query of invocations with their task and host.

        The query gives the invocations in the order they started.
        """
        return (
            sa.select(
                schema.invocations,
                schema.tasks.c.job_id,
                schema.tasks.c.name.label("task"),
                schema.hosts.c.name.label("host"),
            )
            .join(schema.tasks)
            .join(schema.hosts)
            .order_by(schema.invocations.c.id)
        )

    def _task_states(
        self, c: sa.Connection, job_id: int
    ) -> list[models.TaskState]:
        """Returns the states of a job's tasks."""
        return [
            models.TaskState(state)
            for state in c.execute(
                sa.select(schema.tasks.c.state).where(
                    schema.tasks.c.job_id == job_id
                )
            ).scalars()
        ]

    def _job_state(self, c: sa.Connection, job_id: int) -> models.JobState:
        """Returns a job's state, from those of its tasks."""
        return job_state(self._task_states(c, job_id))

    def _job_view(self, c: sa.Connection, row: sa.Row) -> models.JobView:
        """Returns the view of a job's row."""
        states = self._task_states(c, row.id)
        counts = collections.Counter(states)
        state = job_state(states)
        reason = c.execute(
            sa.select(schema.tasks.c.reason)
            .where(
                schema.tasks.c.job_id == row.id,
                schema.tasks.c.reason.is_not(None),
            )
            .limit(1)
        ).scalar()
        return models.JobView(
            id=row.id,
            name=row.name,
            user=row.user,
            scene=row.scene,
            settings=row.settings,
            root=row.root,
            image=row.image,
            kind=models.JobKind(row.kind),
            after=row.after_job,
            frames=row.frames,
            overwrite=row.overwrite == 1,
            layer=row.layer,
            device_kind=models.DeviceKind(row.device_kind),
            state=state,
            waits=self._waits(c, row, state),
            reason=reason,
            submitted=row.submitted,
            finished=row.finished,
            tasks=len(states),
            done=counts[models.TaskState.COMPLETED],
            failed=counts[models.TaskState.FAILED]
            + counts[models.TaskState.CANCELLED],
        )

    def _waits(
        self, c: sa.Connection, row: sa.Row, state: models.JobState
    ) -> str | None:
        """Returns why no host can take a job's queued tasks, if none can.

        That is a queued job that follows a job that has not finished, or a
        queued GPU job while no enabled host has a GPU that umbra can use.
        """
        if state != models.JobState.QUEUED:
            return None
        if row.after_job is not None:
            followed = c.execute(
                sa.select(schema.jobs.c.finished).where(
                    schema.jobs.c.id == row.after_job
                )
            ).first()
            if followed is not None and followed.finished is None:
                return f"job {row.after_job} has to complete first"
        if row.device_kind != models.DeviceKind.GPU:
            return None
        host = c.execute(
            sa.select(schema.hosts.c.id)
            .where(
                schema.hosts.c.state == models.HostState.ENABLED,
                schema.hosts.c.gpus > 0,
            )
            .limit(1)
        ).first()
        if host is not None:
            return None
        return "no enabled host has a GPU that umbra can use"

    def _task_view(self, c: sa.Connection, row: sa.Row) -> models.TaskView:
        """Returns the view of a task's row."""
        invocations = c.execute(
            sa.select(schema.hosts.c.name)
            .select_from(schema.invocations.join(schema.hosts))
            .where(schema.invocations.c.task_id == row.id)
            .order_by(schema.invocations.c.id)
        ).scalars()
        hosts = list(invocations)
        # Only the tasks of a render job have frames and a run directory.
        rendered = (
            c.execute(
                sa.select(schema.jobs.c.kind).where(
                    schema.jobs.c.id == row.job_id
                )
            ).scalar_one()
            == models.JobKind.RENDER
        )
        return models.TaskView(
            job=row.job_id,
            name=row.name,
            first=row.first if rendered else None,
            last=row.last if rendered else None,
            step=row.step,
            directory=row.directory if rendered else None,
            state=models.TaskState(row.state),
            reason=row.reason,
            host=hosts[-1] if hosts else None,
            attempts=row.attempts,
            invocations=len(hosts),
        )

    def _invocation_view(self, row: sa.Row) -> models.InvocationView:
        """Returns the view of a row of _invocations_query."""
        return models.InvocationView(
            id=row.id,
            job=row.job_id,
            task=row.task,
            host=row.host,
            started=row.started,
            ended=row.ended,
            state=models.InvocationState(row.state),
            exit_status=row.exit_status,
            fault=row.fault,
        )

    def _host_view(self, c: sa.Connection, row: sa.Row) -> models.HostView:
        """Returns the view of a host's row."""
        running = c.execute(
            sa.select(schema.tasks.c.job_id, schema.tasks.c.name)
            .select_from(schema.invocations.join(schema.tasks))
            .where(
                schema.invocations.c.host_id == row.id,
                schema.invocations.c.state == models.InvocationState.RUNNING,
            )
        ).first()
        online = row.last_seen >= self._clock() - self._config.loss
        reason = None
        if row.state == models.HostState.QUARANTINED:
            reason = f"quarantined: {row.reason}"
        elif row.state == models.HostState.DISABLED:
            reason = "disabled"
        elif row.missing:
            reason = "lacks the farm's mounts " + ", ".join(
                f"'{mount}'" for mount in row.missing.split(",")
            )
        elif not online:
            reason = "offline"
        return models.HostView(
            name=row.name,
            state=models.HostState(row.state),
            online=online,
            task=(
                task_reference(running.job_id, running.name)
                if running is not None
                else None
            ),
            cpus=row.cpus,
            gpus=row.gpus,
            memory=row.memory,
            version=row.version,
            reason=reason,
            destination=row.destination,
            system=model_of(models.HostSystem, row.system),
            devices=model_of(models.Devices, row.devices),
        )
