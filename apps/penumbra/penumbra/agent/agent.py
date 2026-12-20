# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The agent runs its host's tasks, one step at a time
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).

The agent takes one step every heartbeat period H:

1. **Introduce.** Until the engine knows the host, the agent introduces
   it. The introduction gives the host's name, CPUs, GPUs and memory, and
   the agent's version. The engine refuses an agent of another version.
   The engine answers with H, the fencing F, the grace period and the
   farm's mounts.
2. **Report.** The agent reports each invocation whose container exited,
   with its exit status. It first sends the output the invocation wrote
   since the last heartbeat. Once the engine acknowledges the report, the
   agent removes the container. A running container becomes the host's
   one invocation. An agent that restarts thus finds its invocations by
   their labels, and loses no exit status.
3. **Beat.** The agent sends the invocation's new output, each line with
   its time stamp, as podman's log gives it. It also sends the farm's
   mounts that the host lacks. The answer may order the invocation
   stopped. The agent then has podman stop it: SIGTERM, which suspends
   umbra with 75, then SIGKILL after the grace period. The answer also
   names the images of the unfinished jobs. The agent removes the other
   images of the repositories it ran.
4. **Fence.** After F seconds without reaching the engine, the agent stops
   the invocation as above. It starts nothing until the engine answers
   again. The engine queues the task again only after L. L is longer than
   F, H and the grace period together. By then the host has stopped writing
   into the task's run directory.
5. **Take.** The agent takes a task when the host runs no container, is
   not fenced and lacks no mount. It pulls the job's image, by digest, and
   starts its container. A pull or a start that fails is the host's own
   fault. The agent reports it, and the engine counts it toward the host's
   quarantine.

On SIGTERM, the agent shuts down (shutdown). It stops its invocation, which
suspends, reports the invocation and says goodbye.
"""

from collections.abc import Callable
import dataclasses
import logging
import os

import penumbra
from penumbra import models
from penumbra.agent import engine as engine_module
from penumbra.agent import podman as podman_module

log = logging.getLogger("penumbra.agent")

# The fencing F and the grace period that an agent uses before it first
# reaches the engine. They are the defaults of the configuration
# (penumbra.config).
DEFAULT_FENCE = 60.0
DEFAULT_GRACE = 300.0


class AgentError(Exception):
    """The engine refused the agent, which cannot go on."""


@dataclasses.dataclass(frozen=True)
class Host:
    """The host the agent runs on, as the agent introduces it."""

    name: str
    cpus: int
    gpus: int
    memory: int


@dataclasses.dataclass
class Running:
    """The invocation the host runs."""

    invocation: int
    name: str
    image: str | None
    # How many lines of its output the agent sent to the engine.
    sent: int = 0
    # Whether the agent stopped it already.
    stopped: bool = False


class Agent:
    """An agent. Its caller runs each step."""

    def __init__(
        self,
        engine: engine_module.Engine,
        podman: podman_module.Podman,
        host: Host,
        clock: Callable[[], float],
        exists: Callable[[str], bool] = os.path.isdir,
    ):
        """Makes an agent.

        Args:
            engine: The calls of the engine's API for agents.
            podman: The host's containers and images.
            host: The host.
            clock: A monotonic clock, in seconds.
            exists: Whether a mount is on the host.
        """
        self._engine = engine
        self._podman = podman
        self._host = host
        self._clock = clock
        self._exists = exists
        self._welcome: models.Welcome | None = None
        self._contact = clock()
        self._fenced = False
        self._missing: list[str] = []
        self._current: Running | None = None
        self._repositories: set[str] = set()

    @property
    def period(self) -> float:
        """How long to wait between two steps.

        The period is H, or 1 s until the engine sends H.
        """
        return self._welcome.heartbeat if self._welcome else 1.0

    @property
    def fenced(self) -> bool:
        """Whether the agent fenced itself."""
        return self._fenced

    @property
    def current(self) -> Running | None:
        """The invocation the host runs, if any."""
        return self._current

    def step(self) -> None:
        """Runs one step.

        Raises:
            AgentError: The engine refused the agent's version.
        """
        if self._welcome is None:
            self._introduce()
        self._report_exited()
        if self._welcome is not None:
            self._missing = [
                mount
                for mount in self._welcome.mounts
                if not self._exists(mount)
            ]
            self._beat()
        self._fence()
        if self._welcome is not None:
            self._take()

    def shutdown(self) -> None:
        """Stops the invocation, reports it, and says goodbye.

        The invocation suspends when it stops.
        """
        if self._current is not None and not self._current.stopped:
            self._stop()
        try:
            self._report_exited()
            self._engine.goodbye(self._host.name)
        except (engine_module.Unreachable, engine_module.Refused) as error:
            log.warning("cannot say goodbye to the engine: %s", error)

    def _reached(self) -> None:
        """Records that the engine answered."""
        self._contact = self._clock()
        if self._fenced:
            log.info("the engine answers again: taking work again")
        self._fenced = False

    def _introduce(self) -> None:
        """Introduces the host, if the engine can be reached."""
        try:
            self._welcome = self._engine.introduce(
                models.Introduction(
                    host=self._host.name,
                    version=penumbra.__version__,
                    cpus=self._host.cpus,
                    gpus=self._host.gpus,
                    memory=self._host.memory,
                )
            )
        except engine_module.Unreachable as error:
            log.warning("cannot reach the engine: %s", error)
            return
        except engine_module.Refused as error:
            raise AgentError(error.message) from error
        self._reached()
        log.info("introduced %s to the engine", self._host.name)

    def _report_exited(self) -> None:
        """Reports each exited container, and adopts a running one.

        The agent removes an exited container once the engine acknowledges
        its report. A running container becomes the current invocation,
        when there is none.
        """
        try:
            containers = self._podman.containers()
        except podman_module.PodmanError as error:
            log.warning("cannot list the containers: %s", error)
            return
        for container in containers:
            current = (
                self._current is not None
                and self._current.invocation == container.invocation
            )
            if current and not container.running and not self._send_rest():
                continue
            if container.running:
                if self._current is None:
                    self._current = Running(
                        container.invocation, container.name, None
                    )
                    log.info(
                        "found invocation %d running", container.invocation
                    )
                continue
            try:
                self._engine.report(
                    models.Report(
                        host=self._host.name,
                        invocation=container.invocation,
                        exit_status=container.exit_status,
                    )
                )
            except engine_module.Unreachable:
                continue
            except engine_module.Refused as error:
                if error.status == 404:
                    self._welcome = None
                log.warning(
                    "the engine refused the report of invocation %d: %s",
                    container.invocation,
                    error.message,
                )
                continue
            self._reached()
            log.info(
                "invocation %d exited with %s",
                container.invocation,
                container.exit_status,
            )
            self._podman.remove(container.name)
            if current:
                self._current = None

    def _send_rest(self) -> bool:
        """Sends the output an exited invocation wrote since the last
        heartbeat.

        The agent sends it before it reports the invocation and removes its
        container.

        Returns:
            Whether the engine has it all, so the report may follow.
        """
        current = self._current
        try:
            output = self._podman.logs(current.name)[current.sent :]
        except podman_module.PodmanError as error:
            log.warning("cannot read the output of %s: %s", current.name, error)
            return True
        if not output or self._welcome is None:
            return True
        try:
            self._engine.heartbeat(
                models.Heartbeat(
                    host=self._host.name,
                    invocation=current.invocation,
                    output=output,
                    missing=self._missing,
                )
            )
        except engine_module.Unreachable:
            return False
        except engine_module.Refused as error:
            log.warning("the engine refused the last output: %s", error.message)
            return True
        current.sent += len(output)
        return True

    def _beat(self) -> None:
        """Sends a heartbeat, and follows its orders."""
        current = self._current
        output: list[str] = []
        if current is not None:
            try:
                output = self._podman.logs(current.name)[current.sent :]
            except podman_module.PodmanError as error:
                log.warning(
                    "cannot read the output of %s: %s", current.name, error
                )
        try:
            answer = self._engine.heartbeat(
                models.Heartbeat(
                    host=self._host.name,
                    invocation=None if current is None else current.invocation,
                    output=output,
                    missing=self._missing,
                )
            )
        except engine_module.Unreachable:
            return
        except engine_module.Refused as error:
            if error.status == 404:
                self._welcome = None
            log.warning("the engine refused a heartbeat: %s", error.message)
            return
        self._reached()
        if current is not None:
            current.sent += len(output)
            if answer.stop and not current.stopped:
                log.info(
                    "stopping invocation %d, as the engine asks",
                    current.invocation,
                )
                self._stop()
                self._report_exited()
        self._remove_images(answer.images)

    def _fence(self) -> None:
        """Fences the agent once the engine was silent for F.

        A fenced agent stops its invocation. It starts nothing until the
        engine answers.
        """
        fence = self._welcome.fence if self._welcome else DEFAULT_FENCE
        if self._clock() - self._contact <= fence:
            return
        if not self._fenced:
            log.warning(
                "no answer from the engine for %g s: fenced, stopping the"
                " invocation and starting nothing",
                fence,
            )
        self._fenced = True
        if self._current is not None and not self._current.stopped:
            self._stop()

    def _take(self) -> None:
        """Takes a task, and starts its invocation, when the host may.

        The host may when it is not fenced, lacks no mount and has no
        container.
        """
        if self._fenced or self._current is not None:
            return
        if self._missing:
            log.warning(
                "taking no work: the host lacks the farm's mounts %s",
                ", ".join(self._missing),
            )
            return
        try:
            if self._podman.containers():
                return
        except podman_module.PodmanError as error:
            log.warning("cannot list the containers: %s", error)
            return
        try:
            assignment = self._engine.take(self._host.name)
        except (engine_module.Unreachable, engine_module.Refused) as error:
            log.warning("cannot take a task: %s", error)
            return
        self._reached()
        if assignment is not None:
            self._start(assignment)

    def _start(self, assignment: models.Assignment) -> None:
        """Pulls an assignment's image and starts its container.

        A failure is the host's own fault, and the agent reports it.
        """
        self._repositories.add(podman_module.repository_of(assignment.image))
        try:
            self._podman.pull(assignment.image)
        except podman_module.PodmanError as error:
            self._fault(assignment, f"cannot pull {assignment.image}: {error}")
            return
        try:
            self._podman.run(
                assignment.invocation,
                assignment.job,
                assignment.task,
                assignment.image,
                assignment.arguments,
                self._welcome.mounts,
                self._host.gpus > 0,
            )
        except podman_module.PodmanError as error:
            self._fault(assignment, f"cannot start its container: {error}")
            name = podman_module.container_name(assignment.invocation)
            try:
                self._podman.remove(name)
            except podman_module.PodmanError:
                pass
            return
        self._current = Running(
            assignment.invocation,
            podman_module.container_name(assignment.invocation),
            assignment.image,
        )
        log.info(
            "started invocation %d of task %d/%s",
            assignment.invocation,
            assignment.job,
            assignment.task,
        )

    def _fault(self, assignment: models.Assignment, fault: str) -> None:
        """Reports an invocation that could not run."""
        log.warning("invocation %d: %s", assignment.invocation, fault)
        try:
            self._engine.report(
                models.Report(
                    host=self._host.name,
                    invocation=assignment.invocation,
                    fault=fault,
                )
            )
        except (engine_module.Unreachable, engine_module.Refused) as error:
            log.warning("cannot report the fault: %s", error)

    def _stop(self) -> None:
        """Stops the invocation.

        Podman sends SIGTERM, then SIGKILL after the grace period.
        """
        current = self._current
        grace = self._welcome.grace if self._welcome else DEFAULT_GRACE
        try:
            self._podman.stop(current.name, grace)
        except podman_module.PodmanError as error:
            log.warning("cannot stop %s: %s", current.name, error)
            return
        current.stopped = True

    def _remove_images(self, active: list[str]) -> None:
        """Removes the images that no active job uses.

        Only the repositories the agent ran lose images. The image of the
        current invocation stays.
        """
        keep = set(active)
        if self._current is not None and self._current.image:
            keep.add(self._current.image)
        self._repositories |= {
            podman_module.repository_of(image) for image in active
        }
        try:
            images = self._podman.images()
        except podman_module.PodmanError:
            return
        for image in images:
            if (
                podman_module.repository_of(image) in self._repositories
                and image not in keep
            ):
                try:
                    self._podman.remove_image(image)
                    log.info("removed the image %s, which no job uses", image)
                except podman_module.PodmanError:
                    pass
