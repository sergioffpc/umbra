# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The engine's HTTP API: the calls through which everyone reaches the farm.

The farm's rules are in penumbra.engine.farm. This file turns each HTTP
request into a call of the farm, and what the farm returns into JSON. FastAPI
is the library that does the HTTP.

The token. Every call under ``/api/v1`` carries the farm token
(penumbra.token). Without it, or with another, the answer is 401 and says
nothing of the farm.

Two parts. The calls are in two groups:

- **The public API** is for the command line, and for any other program
  (docs/adr/0054-penumbra-is-umbras-render-farm-manager.md). It covers the
  farm, its view as a whole and what a host needs to join it, the jobs, the
  tasks, the invocations with their output, and the hosts.
- **The agents' API**, under ``/api/v1/agent``, is for penumbra.agent. Its
  calls are introduce, heartbeat, take, report and goodbye. It is internal to
  a release.

The description. The engine describes the public API in OpenAPI, a format for
describing HTTP APIs that programs can read. It is at ``/openapi.json``, and
as a page for people at ``/docs``. Both work without the token, so that a
browser can show the page, and they say nothing of the farm's state. The
agents' API is not in them.

What the engine checks of a job. A client sends a job resolved: it has
already checked the scene, found the image's digest, split the frames and
read the run directories. The engine does not do this again. It refuses a job
only:

- without the farm token (401);
- if a field is missing, unknown or out of range (422);
- if two tasks share a name or a run directory (422);
- if a queued or running task of another job has one of its run directories
  (409);
- if the job that it follows is unknown, of another scene, settings or root,
  or ended without completing (409).

Errors. Each error that these calls answer has one shape,
``{"error": {"status": ..., "message": ...}}``. The message is a sentence for
a person, and the command line shows it. An address or a method that the API
does not have gets the answer of FastAPI itself, ``{"detail": ...}``.

The stream. ``GET /api/v1/output`` gives the output of some jobs, or of the
whole farm, as it comes. The answer does not end until the client closes it.
Each line is one JSON object: a line that an invocation printed, or an event
of the engine. It starts at the moment of the call, and older output is not
in it. The engine looks for new lines every POLL seconds.

Threads. The farm waits for its database, and a server that waits answers
nobody. So each call of the farm runs in a thread of its own, from a pool
that FastAPI keeps. The farm's lock keeps their changes apart.

A database that is away. A server of a database may restart while the engine
runs. A call then fails with 500. An agent makes its heartbeats, its requests
for a task and its reports of an exit status again. A sweep that fails is
written to the log, and the next one does its work.
"""

import asyncio
from collections.abc import AsyncIterator
import contextlib
import dataclasses
import logging
from typing import Annotated

import fastapi
from fastapi import responses
from fastapi import security
from fastapi.concurrency import run_in_threadpool
import fastapi.exceptions
import sqlalchemy as sa

import penumbra
from penumbra import models
from penumbra import token as token_module
from penumbra.engine import farm as farm_module

log = logging.getLogger("penumbra.engine")

PREFIX = "/api/v1"
# How often the stream of output reads what the farm recorded, in seconds.
POLL = 0.5
# The answers that the OpenAPI document lists besides a call's own. Every public
# call may give those of ERRORS. The others are for the calls that name them.
ERRORS = {
    401: {
        "model": models.ErrorBody,
        "description": "No farm token, or not" " the farm's.",
    },
}
NOT_FOUND = {
    404: {
        "model": models.ErrorBody,
        "description": "No such job," " task, invocation or host.",
    }
}
CONFLICT = {
    409: {
        "model": models.ErrorBody,
        "description": "What the call"
        " asks makes no sense for the farm's state, which the"
        " message says.",
    }
}


def error_response(status: int, message: str) -> responses.JSONResponse:
    """Returns the response of an error, in the one shape of every error."""
    body = models.ErrorBody(
        error=models.ErrorDetail(status=status, message=message)
    )
    return responses.JSONResponse(body.model_dump(), status_code=status)


def validation_message(error: fastapi.exceptions.RequestValidationError) -> str:
    """Returns what is wrong with a request, as a sentence."""
    problems = []
    for problem in error.errors():
        where = ".".join(
            str(part) for part in problem.get("loc", ()) if part != "body"
        )
        message = problem.get("msg", "")
        problems.append(f"{where}: {message}" if where else message)
    return "invalid request: " + "; ".join(problems)


@dataclasses.dataclass
class Stream:
    """How far one client's stream of output has come."""

    farm: farm_module.Farm
    # The jobs whose output the client asked for. None is the whole farm.
    jobs: list[int] | None
    # How many bytes of each invocation's output the stream has read, by the
    # invocation's id.
    offsets: dict[int, int]
    # The id of the last event that the stream sent.
    event: int

    @classmethod
    def start(cls, farm: farm_module.Farm, jobs: list[int] | None):
        """Returns a stream that skips what the farm recorded until now."""
        offsets = {
            source.invocation: farm.output.size(source.invocation)
            for source in farm.output_sources(jobs)
        }
        return cls(farm, jobs, offsets, farm.last_event())

    def read(self, now: float) -> list[models.OutputLine]:
        """Returns what the farm recorded since the last read.

        A last line that has no end yet waits for the next read. The output
        comes first, by invocation, and then the events.

        Args:
            now: The time that the lines of output get.
        """
        lines = []
        for source in self.farm.output_sources(self.jobs):
            offset = self.offsets.get(source.invocation, 0)
            data = self.farm.output.read(source.invocation, offset)
            end = data.rfind(b"\n") + 1
            if not end:
                continue
            self.offsets[source.invocation] = offset + end
            for text in data[:end].decode("utf-8", "replace").splitlines():
                lines.append(
                    models.OutputLine(
                        kind=models.OutputKind.OUTPUT,
                        time=now,
                        job=source.job,
                        task=source.task,
                        host=source.host,
                        invocation=source.invocation,
                        text=text,
                    )
                )
        for event in self.farm.events_after(self.event, self.jobs):
            self.event = event.id
            lines.append(
                models.OutputLine(
                    kind=models.OutputKind.EVENT,
                    time=event.time,
                    job=event.job,
                    task=event.task,
                    host=event.host,
                    invocation=None,
                    text=event.text,
                )
            )
        return lines


def create_app(
    farm: farm_module.Farm, token: str, sweep: float | None = None
) -> fastapi.FastAPI:
    """Returns the engine's API over a farm.

    Args:
        farm: The farm.
        token: The farm token every call must carry.
        sweep: How often the farm is swept for lost tasks and old jobs, in
            seconds, while the API runs. None for never, as in tests that
            sweep the farm themselves.
    """

    @contextlib.asynccontextmanager
    async def lifespan(app: fastapi.FastAPI) -> AsyncIterator[None]:
        del app  # Unused: the lifespan only sweeps the farm.
        task = None
        if sweep is not None:

            async def sweeping() -> None:
                while True:
                    await asyncio.sleep(sweep)
                    try:
                        await run_in_threadpool(farm.sweep)
                    except sa.exc.SQLAlchemyError as error:
                        log.warning("the database fails a sweep: %s", error)

            task = asyncio.create_task(sweeping())
        yield
        if task is not None:
            task.cancel()

    app = fastapi.FastAPI(
        title="penumbra",
        version=penumbra.__version__,
        summary="umbra's render farm manager.",
        description=(
            "The engine's public API: whatever penumbra's command line does,"
            " a client does through it. Every call needs the farm token, as"
            " `Authorization: Bearer <token>`. A job comes resolved, its"
            " image digest, tasks, frames and run directories given, and is"
            " not checked again: checking it is the client's."
        ),
        lifespan=lifespan,
    )
    bearer = security.HTTPBearer(auto_error=False)

    def authorize(
        credentials: Annotated[
            security.HTTPAuthorizationCredentials | None,
            fastapi.Depends(bearer),
        ],
    ) -> None:
        if credentials is None or not token_module.matches(
            credentials.credentials, token
        ):
            raise fastapi.HTTPException(
                401, "the farm token is missing, or is not the farm's"
            )

    @app.exception_handler(farm_module.FarmError)
    async def farm_error(request, error: farm_module.FarmError):
        del request  # Unused: the error says it all.
        return error_response(error.status, error.message)

    @app.exception_handler(fastapi.HTTPException)
    async def http_error(request, error: fastapi.HTTPException):
        del request  # Unused: the error says it all.
        return error_response(error.status_code, str(error.detail))

    @app.exception_handler(fastapi.exceptions.RequestValidationError)
    async def invalid(
        request, error: fastapi.exceptions.RequestValidationError
    ):
        del request  # Unused: the error says it all.
        return error_response(422, validation_message(error))

    public = fastapi.APIRouter(
        prefix=PREFIX,
        dependencies=[fastapi.Depends(authorize)],
        responses=ERRORS,
        tags=["public"],
    )
    agent = fastapi.APIRouter(
        prefix=f"{PREFIX}/agent",
        dependencies=[fastapi.Depends(authorize)],
        include_in_schema=False,
    )

    @public.get("/farm", summary="The farm's version, current image and mounts")
    def get_farm() -> models.Farm:
        return farm.farm()

    @public.get(
        "/farm/view",
        summary="The farm as a whole: its engine, its hosts and their devices",
        description="The engine's version, commit and start, the farm's"
        " image and mounts, the kind of its database, the hosts counted by"
        " state, the devices of those that are not offline added up, and the"
        " hosts. `penumbra farm` shows it.",
    )
    def get_farm_view() -> models.FarmView:
        return farm.view()

    @public.get(
        "/farm/host",
        summary="What a host needs to join the farm",
        description="The engine's version, the penumbra image of that"
        " version, which the agents run, the farm's mounts and its grace"
        " period. `penumbra host add` installs an agent from it.",
    )
    def get_host_needs() -> models.HostNeeds:
        return farm.host_needs()

    @public.post(
        "/jobs",
        status_code=201,
        responses={**CONFLICT, 422: {"model": models.ErrorBody}},
        summary="Queue a resolved job",
        description="Queues a job its client resolved and checked: a render"
        " with its tasks, or a denoise or an encode, whose one task the engine"
        " makes. A job"
        " with after waits until the job that it names completed. Refused"
        " with 409 when a run directory of its tasks belongs to a job still"
        " in the queue, which the message names, and when after names a job"
        " that the engine does not know, a job of another scene, settings or"
        " root, or a job that ended without completing. Refused with 422 when"
        " its fields do not fit its kind.",
    )
    def submit(job: models.JobSubmission) -> models.JobView:
        return farm.submit(job)

    @public.get("/jobs", summary="The jobs, oldest first")
    def jobs() -> list[models.JobView]:
        return farm.jobs()

    @public.get(
        "/jobs/{job}", responses=NOT_FOUND, summary="A job and its tasks"
    )
    def job(job: int) -> models.JobDetail:
        return farm.job(job)

    @public.post(
        "/jobs/{job}/stop",
        responses={**NOT_FOUND, **CONFLICT},
        summary="Stop a job",
        description="Suspends its running tasks, which keep their"
        " checkpoints, and takes the rest out of the queue; deletes nothing."
        " Refused with 409 when no task of it is queued or running.",
    )
    def stop_job(job: int) -> models.JobView:
        return farm.stop_job(job)

    @public.get(
        "/jobs/{job}/invocations",
        responses=NOT_FOUND,
        summary="A job's invocations, in the order they started",
    )
    def job_invocations(job: int) -> list[models.InvocationView]:
        return farm.invocations(job)

    @public.get(
        "/jobs/{job}/tasks/{task}", responses=NOT_FOUND, summary="A task"
    )
    def task(job: int, task: str) -> models.TaskView:
        return farm.task(job, task)

    @public.post(
        "/jobs/{job}/tasks/{task}/stop",
        responses={**NOT_FOUND, **CONFLICT},
        summary="Stop a task",
        description="Suspends it if it runs, or takes it out of the queue."
        " Refused with 409 when it is neither queued nor running.",
    )
    def stop_task(job: int, task: str) -> models.TaskView:
        return farm.stop_task(job, task)

    @public.get(
        "/jobs/{job}/tasks/{task}/invocations",
        responses=NOT_FOUND,
        summary="A task's invocations, in the order they started",
    )
    def task_invocations(job: int, task: str) -> list[models.InvocationView]:
        return farm.invocations(job, task)

    @public.get(
        "/invocations/{invocation}/output",
        responses=NOT_FOUND,
        response_class=responses.PlainTextResponse,
        summary="An invocation's output",
        description="Everything it wrote, each line with its time stamp,"
        " as podman's log gave it.",
    )
    def invocation_output(invocation: int) -> responses.PlainTextResponse:
        farm.invocation(invocation)
        return responses.PlainTextResponse(
            farm.output.read(invocation).decode("utf-8", "replace")
        )

    @public.get(
        "/output",
        response_class=responses.StreamingResponse,
        responses={
            200: {
                "content": {"application/x-ndjson": {}},
                "description": "One OutputLine per line, as it comes.",
            },
            **NOT_FOUND,
        },
        summary="Follow the output of jobs, or of the farm",
        description="Streams, from the moment of the call until the client"
        " closes it, the invocations' output and the engine's events of the"
        " given jobs, or of the whole farm without one, each a JSON"
        " OutputLine on a line of its own.",
    )
    async def output(
        job: Annotated[list[int] | None, fastapi.Query()] = None,
    ) -> responses.StreamingResponse:
        for one in job or ():
            await run_in_threadpool(farm.job, one)
        stream = await run_in_threadpool(Stream.start, farm, job)

        async def lines() -> AsyncIterator[bytes]:
            while True:
                for line in await run_in_threadpool(stream.read, farm.now()):
                    yield (line.model_dump_json() + "\n").encode()
                await asyncio.sleep(POLL)

        return responses.StreamingResponse(
            lines(), media_type="application/x-ndjson"
        )

    @public.get("/hosts", summary="The hosts, by name")
    def hosts() -> list[models.HostView]:
        return farm.hosts()

    @public.post(
        "/hosts/{host}/disable",
        responses={**NOT_FOUND, **CONFLICT},
        summary="Take a host out of the farm",
        description="It takes no more tasks; the one it runs finishes.",
    )
    def disable(host: str) -> models.HostView:
        return farm.disable(host)

    @public.post(
        "/hosts/{host}/enable",
        responses={**NOT_FOUND, **CONFLICT},
        summary="Put a host back in the farm, out of quarantine too",
    )
    def enable(host: str) -> models.HostView:
        return farm.enable(host)

    @public.put(
        "/hosts/{host}/destination",
        responses=NOT_FOUND,
        summary="Record how ssh reaches a host",
        description="`penumbra host add` records it, and `penumbra host sync`"
        " reaches the host there.",
    )
    def set_destination(
        host: str, destination: models.Destination
    ) -> models.HostView:
        return farm.set_destination(host, destination.destination)

    @agent.post("/introduce")
    def introduce(introduction: models.Introduction) -> models.Welcome:
        return farm.introduce(introduction)

    @agent.post("/heartbeat")
    def heartbeat(beat: models.Heartbeat) -> models.HeartbeatAnswer:
        return farm.heartbeat(beat)

    @agent.post("/take")
    def take(request: models.Take) -> models.Assignment | None:
        return farm.take(request.host)

    @agent.post("/report")
    def report(report: models.Report) -> models.Acknowledgement:
        return farm.report(report)

    @agent.post("/goodbye")
    def goodbye(request: models.Goodbye) -> models.Acknowledgement:
        farm.goodbye(request.host)
        return models.Acknowledgement()

    app.include_router(public)
    app.include_router(agent)
    return app
