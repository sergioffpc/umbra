# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""A client of the engine's public API: what the command line calls.

Each method is one call of the API (penumbra.engine.api), and gives its
answer as a model (penumbra.models). The command line does nothing to the
engine that another program could not do
(docs/adr/0054-penumbra-is-umbras-render-farm-manager.md). A test holds it to
that: this client may call only what the API's OpenAPI document lists. The
agents have calls of their own (penumbra.agent.engine).

The client finds the engine at the URL in PENUMBRA_ENGINE, or at
``http://localhost:8740``. It sends the farm token with each call
(penumbra.token). If the engine refuses a call, or cannot be reached, the
method raises ClientError.
"""

from collections.abc import Iterator
import os
from urllib import parse

import httpx
import pydantic

from penumbra import models
from penumbra import token as token_module

ENVIRONMENT = "PENUMBRA_ENGINE"
DEFAULT_URL = "http://localhost:8740"
PREFIX = "/api/v1"
# How long the engine may take to answer, in seconds. A stream of output waits
# for its next line without a limit.
TIMEOUT = 30.0


class ClientError(Exception):
    """A call that the engine refused, or that did not reach it."""

    def __init__(self, status: int | None, message: str):
        """Records the HTTP status and a message a person can read.

        The status is None when the call did not reach the engine.
        """
        super().__init__(message)
        self.status = status
        self.message = message


def engine_url() -> str:
    """Returns the engine's URL: PENUMBRA_ENGINE, or the default."""
    return os.environ.get(ENVIRONMENT) or DEFAULT_URL


def segment(name: str) -> str:
    """Returns a name written so that it is one segment of a URL's path.

    A ``/`` in it, for example, becomes ``%2F``.
    """
    return parse.quote(name, safe="")


class Client:
    """The engine's public API, one method per call."""

    def __init__(self, http: httpx.Client):
        """Makes a client over an HTTP client.

        The HTTP client carries the engine's URL and the farm token (see
        connect).
        """
        self._http = http

    @classmethod
    def connect(cls, url: str | None = None, token: str | None = None):
        """Returns a client of the engine at a URL, with a token.

        Args:
            url: The engine's URL; engine_url() when None.
            token: The farm token; token.load() when None.

        Raises:
            penumbra.token.TokenError: There is no token.
        """
        return cls(
            httpx.Client(
                base_url=url or engine_url(),
                headers=token_module.header(token or token_module.load()),
                timeout=TIMEOUT,
            )
        )

    @property
    def url(self) -> str:
        """The engine's URL."""
        return str(self._http.base_url).rstrip("/")

    def close(self) -> None:
        """Closes the client's connections."""
        self._http.close()

    def farm(self) -> models.Farm:
        """Returns the farm's version, current image and mounts."""
        return models.Farm.model_validate(self._call("GET", "/farm"))

    def farm_view(self) -> models.FarmView:
        """Returns the farm as a whole: its engine, the totals of its hosts,
        and the hosts."""
        return models.FarmView.model_validate(self._call("GET", "/farm/view"))

    def host_needs(self) -> models.HostNeeds:
        """Returns what a host needs to join the farm."""
        return models.HostNeeds.model_validate(self._call("GET", "/farm/host"))

    def submit(self, job: models.JobSubmission) -> models.JobView:
        """Queues a resolved job."""
        return models.JobView.model_validate(
            self._call("POST", "/jobs", json=job.model_dump())
        )

    def jobs(self) -> list[models.JobView]:
        """Returns the jobs, oldest first."""
        return pydantic.TypeAdapter(list[models.JobView]).validate_python(
            self._call("GET", "/jobs")
        )

    def job(self, job: int) -> models.JobDetail:
        """Returns a job with its tasks."""
        return models.JobDetail.model_validate(
            self._call("GET", f"/jobs/{job}")
        )

    def stop_job(self, job: int) -> models.JobView:
        """Stops a job."""
        return models.JobView.model_validate(
            self._call("POST", f"/jobs/{job}/stop")
        )

    def task(self, job: int, task: str) -> models.TaskView:
        """Returns a task of a job."""
        return models.TaskView.model_validate(
            self._call("GET", f"/jobs/{job}/tasks/{segment(task)}")
        )

    def stop_task(self, job: int, task: str) -> models.TaskView:
        """Stops a task of a job."""
        return models.TaskView.model_validate(
            self._call("POST", f"/jobs/{job}/tasks/{segment(task)}/stop")
        )

    def invocations(
        self, job: int, task: str | None = None
    ) -> list[models.InvocationView]:
        """Returns the invocations of a job, or of one of its tasks."""
        path = f"/jobs/{job}/invocations"
        if task is not None:
            path = f"/jobs/{job}/tasks/{segment(task)}/invocations"
        return pydantic.TypeAdapter(
            list[models.InvocationView]
        ).validate_python(self._call("GET", path))

    def output(self, invocation: int) -> str:
        """Returns an invocation's output."""
        return self._request("GET", f"/invocations/{invocation}/output").text

    def follow(
        self, jobs: list[int] | None = None
    ) -> Iterator[models.OutputLine]:
        """Follows the output of some jobs, or of the farm, from now on.

        The method makes the call before it returns. So whatever the farm
        records after that is in the stream.

        Args:
            jobs: The ids of the jobs. None or an empty list is the farm.

        Returns:
            The lines as they come, until the caller closes the iterator.

        Raises:
            ClientError: The engine refused the call, or cannot be reached.
        """
        params = [("job", str(job)) for job in jobs or ()]
        request = self._http.build_request(
            "GET", f"{PREFIX}/output", params=params, timeout=None
        )
        try:
            response = self._http.send(request, stream=True)
        except httpx.HTTPError as error:
            raise ClientError(None, self._unreachable(error)) from error
        if response.is_error:
            response.read()
            response.close()
            raise self._error(response)
        return self._lines(response)

    def _lines(self, response: httpx.Response) -> Iterator[models.OutputLine]:
        """Yields the lines of a stream of output, and closes it at the end."""
        try:
            for line in response.iter_lines():
                if line:
                    yield models.OutputLine.model_validate_json(line)
        except httpx.HTTPError as error:
            raise ClientError(None, self._unreachable(error)) from error
        finally:
            response.close()

    def hosts(self) -> list[models.HostView]:
        """Returns the hosts."""
        return pydantic.TypeAdapter(list[models.HostView]).validate_python(
            self._call("GET", "/hosts")
        )

    def disable(self, host: str) -> models.HostView:
        """Takes a host out of the farm."""
        return models.HostView.model_validate(
            self._call("POST", f"/hosts/{segment(host)}/disable")
        )

    def enable(self, host: str) -> models.HostView:
        """Puts a host back in the farm."""
        return models.HostView.model_validate(
            self._call("POST", f"/hosts/{segment(host)}/enable")
        )

    def set_destination(self, host: str, destination: str) -> models.HostView:
        """Records how ``ssh`` reaches a host."""
        return models.HostView.model_validate(
            self._call(
                "PUT",
                f"/hosts/{segment(host)}/destination",
                json=models.Destination(destination=destination).model_dump(),
            )
        )

    def _call(self, method: str, path: str, **kwargs) -> object:
        """Calls the API and returns its JSON."""
        return self._request(method, path, **kwargs).json()

    def _request(self, method: str, path: str, **kwargs) -> httpx.Response:
        """Calls the API.

        Raises:
            ClientError: The engine answered an error, or cannot be reached.
        """
        try:
            response = self._http.request(method, f"{PREFIX}{path}", **kwargs)
        except httpx.HTTPError as error:
            raise ClientError(None, self._unreachable(error)) from error
        if response.is_error:
            raise self._error(response)
        return response

    def _unreachable(self, error: httpx.HTTPError) -> str:
        """Returns the message of an engine that cannot be reached."""
        return f"cannot reach the engine at {self._http.base_url}: {error}"

    @staticmethod
    def _error(response: httpx.Response) -> ClientError:
        """Returns the error an engine's answer holds."""
        try:
            body = models.ErrorBody.model_validate_json(response.content)
            return ClientError(body.error.status, body.error.message)
        except pydantic.ValidationError:
            return ClientError(
                response.status_code,
                f"the engine answered {response.status_code}:"
                f" {response.text.strip()}",
            )
