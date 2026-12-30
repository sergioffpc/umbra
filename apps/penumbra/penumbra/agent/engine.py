# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The calls that an agent makes to the engine.

They are the agents' part of the engine's API (penumbra.engine.api). It is
internal to a release, since an engine works only with agents of its own
version. One call is of the public API, which outlives a release: the one
that asks for what a host needs, which gives the engine's version and image.
An agent that the engine refuses makes it, to move to the engine's version
(penumbra.agent.agent). A call fails in one of two ways:

- The engine answers with an error. The call raises Refused, with the
  engine's message.
- The engine does not answer. The call raises Unreachable. When this lasts
  longer than F seconds, the agent stops its task (penumbra.agent.agent, on
  fencing).
"""

import httpx
import pydantic

from penumbra import models
from penumbra import token as token_module

PREFIX = "/api/v1/agent"
# The public call of what a host needs (penumbra.engine.api).
HOST_NEEDS = "/api/v1/farm/host"
# How long the engine may take to accept a connection, and then to answer, in
# seconds. After it, the engine counts as unreachable.
TIMEOUT = 10.0


class Unreachable(Exception):
    """The engine could not be reached, or did not answer in time."""


class Refused(Exception):
    """The engine refused a call, with its status and message."""

    def __init__(self, status: int, message: str):
        super().__init__(message)
        self.status = status
        self.message = message


class Engine:
    """The engine, as an agent calls it."""

    def __init__(self, http: httpx.Client):
        """Makes the engine's calls over an HTTP client.

        The HTTP client carries the engine's URL and the farm token.
        """
        self._http = http

    @classmethod
    def connect(cls, url: str, token: str):
        """Returns the engine at a URL, called with the farm token."""
        return cls(
            httpx.Client(
                base_url=url,
                headers=token_module.header(token),
                timeout=TIMEOUT,
            )
        )

    def introduce(self, introduction: models.Introduction) -> models.Welcome:
        """Introduces the host, and returns the farm's times and mounts."""
        return models.Welcome.model_validate(
            self._call("introduce", introduction)
        )

    def heartbeat(self, beat: models.Heartbeat) -> models.HeartbeatAnswer:
        """Sends a heartbeat, and returns the engine's orders."""
        return models.HeartbeatAnswer.model_validate(
            self._call("heartbeat", beat)
        )

    def take(self, host: str) -> models.Assignment | None:
        """Asks for a task, and returns it, or None when there is none."""
        answer = self._call("take", models.Take(host=host))
        return (
            None if answer is None else models.Assignment.model_validate(answer)
        )

    def report(self, report: models.Report) -> None:
        """Reports how an invocation ended.

        The method returns once the engine acknowledges the report.
        """
        self._call("report", report)

    def goodbye(self, host: str) -> None:
        """Tells the engine that the agent stops."""
        self._call("goodbye", models.Goodbye(host=host))

    def host_needs(self) -> models.HostNeeds:
        """Returns what a host needs: the engine's version and image."""
        try:
            response = self._http.get(HOST_NEEDS)
        except httpx.HTTPError as error:
            raise Unreachable(str(error)) from error
        try:
            return models.HostNeeds.model_validate(answer_of(response))
        except pydantic.ValidationError as error:
            raise Refused(response.status_code, str(error)) from error

    def _call(self, name: str, body: pydantic.BaseModel) -> object:
        """Calls the engine, and returns the JSON of its answer.

        Raises:
            Unreachable: The engine did not answer.
            Refused: The engine answered with an error.
        """
        try:
            response = self._http.post(
                f"{PREFIX}/{name}", json=body.model_dump()
            )
        except httpx.HTTPError as error:
            raise Unreachable(str(error)) from error
        return answer_of(response)


def answer_of(response: httpx.Response) -> object:
    """Returns the JSON of the engine's answer.

    Raises:
        Refused: The engine answered with an error.
    """
    if response.is_error:
        try:
            error = models.ErrorBody.model_validate_json(response.content)
        except pydantic.ValidationError:
            raise Refused(response.status_code, response.text) from None
        raise Refused(error.error.status, error.error.message)
    return response.json()
