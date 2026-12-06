# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The agents' calls of the engine's API, internal to a release.

An error the engine answers is raised as Refused, with its message; an
engine that cannot be reached, as Unreachable, which is what fences an
agent.
"""

import httpx
import pydantic

from penumbra import models
from penumbra import token as token_module

PREFIX = "/api/v1/agent"
# How long a call may take, in seconds.
TIMEOUT = 10.0


class Unreachable(Exception):
    """The engine could not be reached."""


class Refused(Exception):
    """The engine refused a call, with its status and message."""

    def __init__(self, status: int, message: str):
        super().__init__(message)
        self.status = status
        self.message = message


class Engine:
    """The engine, as an agent calls it."""

    def __init__(self, http: httpx.Client):
        """Calls the engine through an HTTP client with its URL and token."""
        self._http = http

    @classmethod
    def connect(cls, url: str, token: str):
        """Returns the engine at a URL, called with a token."""
        return cls(
            httpx.Client(
                base_url=url,
                headers=token_module.header(token),
                timeout=TIMEOUT,
            )
        )

    def introduce(self, introduction: models.Introduction) -> models.Welcome:
        """Introduces the host."""
        return models.Welcome.model_validate(
            self._call("introduce", introduction)
        )

    def heartbeat(self, beat: models.Heartbeat) -> models.HeartbeatAnswer:
        """Sends a heartbeat, and returns the engine's orders."""
        return models.HeartbeatAnswer.model_validate(
            self._call("heartbeat", beat)
        )

    def take(self, host: str) -> models.Assignment | None:
        """Asks for a task."""
        answer = self._call("take", models.Take(host=host))
        return (
            None if answer is None else models.Assignment.model_validate(answer)
        )

    def report(self, report: models.Report) -> None:
        """Reports how an invocation ended; returns once acknowledged."""
        self._call("report", report)

    def goodbye(self, host: str) -> None:
        """Says the agent stops."""
        self._call("goodbye", models.Goodbye(host=host))

    def _call(self, name: str, body: pydantic.BaseModel) -> object:
        """Calls the engine, and returns its JSON."""
        try:
            response = self._http.post(
                f"{PREFIX}/{name}", json=body.model_dump()
            )
        except httpx.HTTPError as error:
            raise Unreachable(str(error)) from error
        if response.is_error:
            try:
                error = models.ErrorBody.model_validate_json(response.content)
                raise Refused(error.error.status, error.error.message)
            except pydantic.ValidationError:
                raise Refused(response.status_code, response.text) from None
        return response.json()
