# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The farm holds the engine's state and the rules that change it.

The state is the queue, the hosts and the invocations. The farm speaks no
HTTP: penumbra.engine.api serves it
(docs/adr/0054-penumbra-is-umbras-render-farm-manager.md,
docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).

- **The queue is first in, first out.** A host takes the first queued task
  of the oldest job, in the order of the job's frames. A task queued again
  after a suspend (75) or a loss goes first of its job. There are no
  priorities and no preemption. A host runs one task at a time.
- **The exit status alone decides** what happens to a task. A task that
  fails leaves the rest of its job running. Each status leads to one state:
  - 0: completed;
  - 75: suspended, and queued again first of its job;
  - 1, a signal or any other status: queued again up to ``retries``
    times, then failed;
  - 2: failed at once, since a retry repeats a usage error;
  - 130: cancelled, by someone on its host.
- **A lost task** is one whose host sent no heartbeat for L seconds. The
  engine queues it again first of its job, and counts no retry. By then its
  agent has fenced itself, and stopped writing to the run directory.
- **A host is quarantined** after K faults of its own in a row. A fault is
  an image the host could not pull or a container it could not start. A
  quarantined host takes no work until someone enables it again. Its faults
  use none of the task's retries.
- **A stopped task** leaves the queue at once when it is queued. When it
  runs, the next heartbeat's answer orders its agent to suspend it. Any exit
  but 0 then leaves it stopped. Nothing is deleted: rendering the job again
  resumes it.
- **A finished job** has no task queued or running. The engine forgets it,
  with its output, after the retention period.

Every change happens in one transaction, under one lock. The engine is one
process, and the database belongs to it alone. The clock is injected, so
that tests can move time on.
"""

import collections
from collections.abc import Callable, Iterable, Sequence
import dataclasses
import threading
import time

import sqlalchemy as sa

import penumbra
from penumbra import config as config_module
from penumbra import exit_status
from penumbra import frames
from penumbra import models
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


class Invalid(FarmError):
    """A request that contradicts itself."""

    status = 422


@dataclasses.dataclass(frozen=True)
class EventRow:
    """A line of the engine's events, as the stream of output reads it."""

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

    The first rule that holds decides:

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


def task_reference(job: int, task: str) -> str:
    """Returns how the command line names a task: ``<job>/<task>``."""
    return f"{job}/{task}"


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
            clock: The time, in seconds since the epoch.
        """
        self._db = database
        self._config = configuration
        self._output = output
        self._clock = clock
        self._lock = threading.Lock()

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

    def submit(self, job: models.JobSubmission) -> models.JobView:
        """Queues a resolved job, which its client has checked.

        Raises:
            Invalid: Two of its tasks share a name or a run directory.
            Conflict: A run directory of its tasks belongs to a job still in
                the queue. The message names that job.
        """
        names = [task.name for task in job.tasks]
        directories = [task.directory for task in job.tasks]
        if len(set(names)) != len(names):
            raise Invalid("two tasks of the job have the same name")
        if len(set(directories)) != len(directories):
            raise Invalid("two tasks of the job have the same run directory")
        with self._lock, self._db.begin() as c:
            self._refuse_busy_directories(c, directories)
            now = self._clock()
            job_id = c.execute(
                schema.jobs.insert().values(
                    name=job.name,
                    user=job.user,
                    scene=job.scene,
                    settings=job.settings,
                    root=job.root,
                    image=job.image,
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
                        "name": task.name,
                        "first": task.first,
                        "last": task.last,
                        "step": task.step,
                        "directory": task.directory,
                        "state": models.TaskState.QUEUED,
                        "front": 0,
                        "attempts": 0,
                        "stop": 0,
                    }
                    for position, task in enumerate(job.tasks)
                ],
            )
            self._event(
                c,
                f"job {job_id} '{job.name}' of {job.user} queued:"
                f" {len(job.tasks)} tasks",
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
        """Stops a job.

        The queued tasks leave the queue. The agents of the running tasks
        suspend them.

        Raises:
            NotFound: The engine keeps no such job.
            Conflict: No task of it is queued or running.
        """
        with self._lock, self._db.begin() as c:
            row = self._job_row(c, job_id)
            active = c.execute(
                schema.tasks.select().where(
                    schema.tasks.c.job_id == job_id,
                    schema.tasks.c.state.in_(ACTIVE),
                )
            ).all()
            if not active:
                state = self._job_view(c, row).state
                raise Conflict(f"job {job_id} is {state}: nothing to stop")
            for task in active:
                self._stop(c, task)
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

        Enabling a host clears its faults.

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
        """Returns the invocations whose output the stream reads.

        These are the invocations whose output may still grow, or grew
        since the stream last read it. They are the running ones, and those
        that ended within L.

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

        Returns:
            The farm's timing and mounts, which the agent follows.

        Raises:
            Conflict: The agent is of another version than the engine.
        """
        if introduction.version != penumbra.__version__:
            raise Conflict(
                f"the agent of {introduction.host} is penumbra"
                f" {introduction.version}, the engine penumbra"
                f" {penumbra.__version__}: run the engine's version"
            )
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
            }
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
        )

    def heartbeat(self, beat: models.Heartbeat) -> models.HeartbeatAnswer:
        """Records an agent's heartbeat and its invocation's new output.

        The answer carries the engine's orders. It says whether to stop the
        invocation, and which images to keep. The images to keep are those
        of the jobs that have not finished.

        Raises:
            NotFound: The host has not introduced itself.
        """
        with self._lock, self._db.begin() as c:
            host = self._host_row(c, beat.host)
            c.execute(
                schema.hosts.update()
                .where(schema.hosts.c.id == host.id)
                .values(last_seen=self._clock(), missing=",".join(beat.missing))
            )
            stop = False
            if beat.invocation is not None:
                stop = self._beat_invocation(c, host.id, beat)
            images = c.execute(
                sa.select(schema.jobs.c.image)
                .distinct()
                .where(schema.jobs.c.finished.is_(None))
                .order_by(schema.jobs.c.image)
            ).scalars()
            return models.HeartbeatAnswer(stop=stop, images=list(images))

    def take(self, name: str) -> models.Assignment | None:
        """Hands a host the first task of the queue, if the host takes work.

        Returns:
            The invocation to run. None when the host is disabled,
            quarantined, lacks a mount or runs a task already, or when the
            queue is empty.

        Raises:
            NotFound: The host has not introduced itself.
        """
        with self._lock, self._db.begin() as c:
            host = self._host_row(c, name)
            if host.state != models.HostState.ENABLED or host.missing:
                return None
            if self._running_on(c, host.id) is not None:
                return None
            task = c.execute(
                sa.select(schema.tasks, schema.jobs.c.image)
                .join(schema.jobs)
                .where(schema.tasks.c.state == models.TaskState.QUEUED)
                .order_by(
                    schema.jobs.c.id,
                    schema.tasks.c.front.desc(),
                    schema.tasks.c.position,
                )
                .limit(1)
            ).first()
            if task is None:
                return None
            job = self._job_row(c, task.job_id)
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
                image=task.image,
                arguments=frames.render_arguments(
                    job.scene,
                    job.root,
                    job.settings,
                    task.first,
                    task.last,
                    task.step,
                ),
            )

    def report(self, report: models.Report) -> models.Acknowledgement:
        """Records how an invocation ended, and decides its task's state.

        Some reports change nothing, and the engine acknowledges them all
        the same. Such a report names an invocation the engine no longer
        keeps, or one that ended already, by a loss or an earlier report.
        An agent that restarts can then report every container it finds.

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
            self._update_finished(c, task.job_id)
            return models.Acknowledgement()

    def goodbye(self, name: str) -> None:
        """Records that a host's agent stopped.

        The host is offline at once. An invocation that the agent left
        running is lost at the next sweep.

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
        """Applies the farm's time limits.

        The sweep queues again the tasks whose host was silent for L. It
        forgets the jobs that finished longer ago than the retention period.
        """
        with self._lock, self._db.begin() as c:
            self._lose(c)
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
        """Records an event of the engine."""
        c.execute(
            schema.events.insert().values(
                time=self._clock(), job_id=job, task=task, host=host, text=text
            )
        )

    def _refuse_busy_directories(
        self, c: sa.Connection, directories: Sequence[str]
    ) -> None:
        """Refuses run directories that a task still in the queue holds.

        Raises:
            Conflict: A run directory is busy. The message names its jobs.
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
        """Stops an active task.

        A queued task leaves the queue. A running task is marked, and its
        agent suspends it.
        """
        if task.state == models.TaskState.QUEUED:
            self._set_task(c, task.id, state=models.TaskState.STOPPED, stop=1)
        else:
            self._set_task(c, task.id, stop=1)

    def _update_finished(self, c: sa.Connection, job_id: int) -> None:
        """Sets when a job finished, once none of its tasks is active."""
        active = c.execute(
            sa.select(sa.func.count())
            .select_from(schema.tasks)
            .where(
                schema.tasks.c.job_id == job_id,
                schema.tasks.c.state.in_(ACTIVE),
            )
        ).scalar()
        if active == 0:
            c.execute(
                schema.jobs.update()
                .where(
                    schema.jobs.c.id == job_id,
                    schema.jobs.c.finished.is_(None),
                )
                .values(finished=self._clock())
            )

    def _beat_invocation(
        self, c: sa.Connection, host_id: int, beat: models.Heartbeat
    ) -> bool:
        """Records a heartbeat's output.

        Returns:
            Whether the invocation must stop. It must when the engine does
            not know it, when it ended already, or when its task is stopped.
        """
        invocation = c.execute(
            schema.invocations.select().where(
                schema.invocations.c.id == beat.invocation,
                schema.invocations.c.host_id == host_id,
            )
        ).first()
        if invocation is None:
            return True
        self._output.append(invocation.id, beat.output)
        if invocation.state != models.InvocationState.RUNNING:
            return True
        stop = c.execute(
            sa.select(schema.tasks.c.stop).where(
                schema.tasks.c.id == invocation.task_id
            )
        ).scalar()
        return bool(stop)

    def _fault(
        self,
        c: sa.Connection,
        host: sa.Row,
        invocation: int,
        task: sa.Row,
        fault: str | None,
    ) -> None:
        """Records an invocation that its host could not run.

        The task is queued again first of its job, and no retry is counted.
        A stopped task stays stopped instead. The host is quarantined at its
        K-th fault in a row.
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
            f"task {reference} could not run on {host.name}: {fault}",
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
        """Records an invocation's exit status.

        The exit status decides the task's state. An exit clears the host's
        faults.
        """
        self._end_invocation(
            c,
            invocation,
            state=models.InvocationState.EXITED,
            exit_status=status,
        )
        c.execute(
            schema.hosts.update()
            .where(schema.hosts.c.id == host.id)
            .values(faults=0)
        )
        state, front, attempts, text = self._after_exit(task, status)
        self._set_task(c, task.id, state=state, front=front, attempts=attempts)
        self._event(
            c,
            f"task {task_reference(task.job_id, task.name)} exited with"
            f" {status} on {host.name}: {text}",
            job=task.job_id,
            task=task.name,
            host=host.name,
        )

    def _after_exit(
        self, task: sa.Row, status: int
    ) -> tuple[models.TaskState, int, int, str]:
        """Returns what an invocation's exit status makes of its task.

        Returns:
            The task's state, front and attempts, and the words of the
            event.
        """
        if status == exit_status.SUCCESS:
            return models.TaskState.COMPLETED, 0, task.attempts, "completed"
        if task.stop:
            return models.TaskState.STOPPED, 0, task.attempts, "stopped"
        if status == exit_status.SUSPENDED:
            return (
                models.TaskState.QUEUED,
                1,
                task.attempts,
                "suspended, queued again first of its job",
            )
        if status == exit_status.CANCELLED:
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

    def _lose(self, c: sa.Connection) -> None:
        """Ends as lost each invocation whose host was silent for L.

        The task of a lost invocation is queued again first of its job. A
        stopped task stays stopped instead.
        """
        silent = self._clock() - self._config.loss
        lost = c.execute(
            sa.select(
                schema.invocations.c.id,
                schema.hosts.c.name.label("host"),
                schema.tasks.c.id.label("task_id"),
                schema.tasks.c.job_id,
                schema.tasks.c.name,
                schema.tasks.c.stop,
            )
            .join(schema.hosts)
            .join(schema.tasks)
            .where(
                schema.invocations.c.state == models.InvocationState.RUNNING,
                schema.hosts.c.last_seen < silent,
            )
        ).all()
        for row in lost:
            self._end_invocation(c, row.id, state=models.InvocationState.LOST)
            if row.stop:
                self._set_task(c, row.task_id, state=models.TaskState.STOPPED)
            else:
                self._set_task(
                    c, row.task_id, state=models.TaskState.QUEUED, front=1
                )
            self._event(
                c,
                f"task {task_reference(row.job_id, row.name)} lost: {row.host}"
                f" was silent for {self._config.loss:g} s"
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

    def _job_view(self, c: sa.Connection, row: sa.Row) -> models.JobView:
        """Returns the view of a job's row."""
        states = [
            models.TaskState(state)
            for state in c.execute(
                sa.select(schema.tasks.c.state).where(
                    schema.tasks.c.job_id == row.id
                )
            ).scalars()
        ]
        counts = collections.Counter(states)
        return models.JobView(
            id=row.id,
            name=row.name,
            user=row.user,
            scene=row.scene,
            settings=row.settings,
            root=row.root,
            image=row.image,
            state=job_state(states),
            submitted=row.submitted,
            finished=row.finished,
            tasks=len(states),
            done=counts[models.TaskState.COMPLETED],
            failed=counts[models.TaskState.FAILED]
            + counts[models.TaskState.CANCELLED],
        )

    def _task_view(self, c: sa.Connection, row: sa.Row) -> models.TaskView:
        """Returns the view of a task's row."""
        invocations = c.execute(
            sa.select(schema.hosts.c.name)
            .select_from(schema.invocations.join(schema.hosts))
            .where(schema.invocations.c.task_id == row.id)
            .order_by(schema.invocations.c.id)
        ).scalars()
        hosts = list(invocations)
        return models.TaskView(
            job=row.job_id,
            name=row.name,
            first=row.first,
            last=row.last,
            step=row.step,
            directory=row.directory,
            state=models.TaskState(row.state),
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
        )
