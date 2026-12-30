# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The agent, which runs the tasks of its host. This file owns what the agent
is, and what fencing is.

The problem. The engine holds the queue of the farm's tasks, and runs on one
machine. The tasks render on other machines, the hosts. On each host,
something has to start umbra, pass on what it prints, stop it on request, and
tell the engine how it ended.

The solution. An agent runs on each host
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md). The agent
always calls the engine, and never the other way round. So what the engine
wants of an agent comes back in the answer to the agent's next call. The call
that an agent repeats, to say that its host is alive, is its heartbeat.

The step. The agent repeats one step. After each, it waits H seconds, the
heartbeat period, 10 by default:

1. **Introduce.** An agent that the engine does not know yet introduces its
   host: its name, CPUs, usable GPUs and memory, its software, its devices
   once umbra has described them, and the agent's own version. The engine
   refuses an agent of another version. The agent then moves to the
   engine's version, or ends (see "The engine's version" below).
   The answer holds what the agent needs: H, the times F and grace that are
   explained below, the mounts of the farm, and the farm's image of umbra. A
   mount is a directory of a shared disk, which every host sees at the same
   path. Then the agent asks umbra for the devices (see "The devices"
   below).
2. **Report.** The agent asks podman for its containers. For one that ended,
   it sends the last lines of output, then the exit status. If a container
   neither runs nor has an exit status, the agent reports a fault of the host
   instead. Once the engine has acknowledged the report, the agent removes the
   container.
3. **Beat.** The agent sends its heartbeat, with what umbra printed since the
   last one, the mounts that the host lacks, and the count of its GPUs. The
   first heartbeat after umbra has described the devices carries them too. The
   answer says how much of the output the engine holds (see "A restart"
   below). It may say to stop the invocation, the one run of umbra that the
   host has. If its image was still being downloaded, this is also when the
   agent may start its container (see "A pull" below). The answer also names
   the invocation that the engine counts on the host (see "A stranded
   invocation" below). And it lists the images of the jobs that have not
   finished. The agent removes the other images of the same repositories, to
   free the disk, but keeps the farm's.
4. **Fence.** If the engine has not answered for more than F seconds, the
   agent stops its invocation.
5. **Take.** The agent asks for a task, if the host runs none, is not fenced
   and has every mount. It pulls the job's image, which downloads it unless
   the host has it, and starts the container. If either fails, the fault is
   the host's own and not the task's. The agent reports it as such, and the
   engine counts it (penumbra.engine.farm, on quarantine).

The devices. The engine gives the task of a GPU job only to a host with a GPU
that umbra can use, and the agent asks umbra which ones those are
(penumbra.agent.gpus). It runs ``umbra devices --json`` in a container of the
farm's image, with the host's GPUs if it shows any. umbra's answer also
describes each CPU node and GPU, which the agent passes on to the engine, so
that ``penumbra host`` shows them. The download of that image may take long,
so the question goes on beside the steps. Until umbra answers, the host counts
0 GPUs, and takes the tasks of CPU jobs. If the question fails, the agent logs
why, and asks again after RECHECK seconds. Once umbra has answered, the agent
does not ask again until it restarts.

The software. The agent reads the host's software as it starts: podman's
version and the host's OS, which podman gives (penumbra.agent.podman), the
kernel's release, and the time it starts. It sends them in the introduction.

Only the container of a GPU job's task gets the host's GPUs.

A pull. The download of an image can take longer than L, the time after which
the engine takes a silent host for lost. So the download goes on beside the
steps, and the agent does not wait for its end. Each heartbeat meanwhile names
the invocation, as it does once the container runs. That tells the engine that
the host has the task.

The engine may have ended the invocation during the download. The task may
even run on another host by then. So the agent starts the container only right
after the engine has answered a call, and only if that answer leaves the
invocation to this host:

- the answer that gave the task, if the pull ends within PULL_WAIT, 1 s. It
  does when the host has the image already;
- otherwise, the answer to the first heartbeat after the download has ended.

If the answer says to stop, no container starts. The agent reports the
invocation with 75, the status of an umbra that was suspended
(penumbra.exit_status), since the task can go on later in the same way.

A stranded invocation. The engine may count an invocation that the host does
not have (penumbra.engine.farm). The answer to a heartbeat names the one that
it counts. If the host does not have it, the agent says so in the heartbeat
after that. It does so only if podman lists no container of the invocation. If
podman does not answer, or if a container that ended is still to be reported,
the agent says nothing of it.

A removed container. Someone may remove the container of the host's
invocation, as with `podman rm -f`. The agent sees it in step 2: podman
answers, and does not list the container. The agent then lets go of the
invocation, which is stranded from then on, and ends as the paragraph above
says. While podman does not answer, the agent keeps the invocation, since its
container may still run.

Stopping an invocation. podman sends umbra the signal SIGTERM. umbra then
writes a checkpoint, the file from which it can go on later, and exits with
75. The grace period is the time that umbra gets for this, 300 s by default.
After it, podman sends SIGKILL, which ends umbra at once.

A restart. podman keeps a container, and its exit status, until someone
removes it. The labels on the container say which invocation it is. So an
agent that restarts finds its containers again, and no exit status is lost.

It does not know how much of the output the agent before it had sent. The
engine does: the answer to a heartbeat says how many lines of the invocation's
output the engine holds. podman gives the agent the whole output each time. So
the agent first sends a heartbeat without output, and then goes on after the
lines that the engine holds:

- if umbra still runs, with the next heartbeat;
- if umbra ended meanwhile, at once, before it reports the exit status and
  removes the container.

For example, umbra has printed 5 lines, and the engine holds 3 of them. The
new agent hears 3, and sends lines 4 and 5.

The agent asks in the same way after a heartbeat that failed. The engine may
have kept its lines, and only the answer was lost.

The agent before it may also have died after it created the container, and
before it started it. Or the whole host went down while umbra ran. Then the
container has no exit status, and the agent reports a fault of the host. The
engine queues the task again.

Fencing. Suppose the network of a host fails. The engine hears nothing, and
has to give the host's task to another host. But the first host may be well,
and still render. Two umbra would then write into one run directory, and
spoil each other's files. The engine cannot stop the first one, since it
cannot reach it. So the agent has to stop it by itself, in time. That is
fencing. Two limits put the two events in order:

- F, 60 s by default: how long an agent goes on without an answer of the
  engine. After it, the agent stops its invocation, and starts nothing until
  the engine answers again.
- L, 420 s by default: how long the engine waits for a heartbeat. After it,
  the engine takes the task as lost, and queues it again.

For example, a host loses the network at 0 s, with the default times:

    seconds   the cut-off host                   the engine
    ───────   ────────────────────────────────   ──────────────────────────
      0       still renders                      waits for a heartbeat
     60 (F)   may no longer go on
     70       at the latest, the agent notices,
              and podman sends SIGTERM
    370       at the latest, podman sends
              SIGKILL: umbra has ended
    420 (L)                                      queues the task again, for
                                                 another host

The agent looks at the clock once per step, so it may notice F up to H
seconds late: at 60 + 10 = 70 s. The grace period then ends at 70 + 300 =
370 s. L comes later, so umbra has ended when another host gets the task. In
general, L has to be longer than F, H and the grace period together. The
engine refuses a configuration where it is not (penumbra.config).

What fencing does not cover:

- An agent that is not running stops nothing. If it is killed, and stays
  away longer than L, its container goes on while another host takes the
  task.
- A call that gets no answer takes time too, which the 370 s leave out
  (TIMEOUT in penumbra.agent.engine).

The engine's version. The engine works only with agents of its own version
(penumbra.engine.farm). An agent installed by ``penumbra host add`` runs from
a local tag, ``localhost/penumbra-agent:current``, which its systemd unit
names, and which the command gives the agent as ``--follow``. When the engine
refuses the agent's version, the agent asks the engine for its version and
its image, and then:

1. shuts down, as on SIGTERM (see "The end" below): it stops its invocation
   with the grace period, reports it, and says goodbye. umbra writes its
   checkpoint, and the task goes back into the queue, with its job's image of
   umbra;
2. pulls the penumbra image of the engine's version;
3. moves the local tag to that image;
4. ends, with the exception Upgraded. systemd then starts the agent again,
   from the image that the tag names now.

    the engine is 0.7.0, the agent 0.6.1
    ────────────────────────────────────
    localhost/penumbra-agent:current ──▶ ghcr.io/sergioffpc/penumbra:0.6.1
                         after step 3 ──▶ ghcr.io/sergioffpc/penumbra:0.7.0

The engine is the one source of the farm's version, so the agent moves to an
older version only when the engine is of it. If the engine cannot be reached,
the agent stays as it is, and fences itself as an agent does. The download
goes on beside the steps, so that SIGTERM ends the agent meanwhile. If the
pull or the tag fails, the agent logs why, and tries again after RECHECK
seconds. It asks the engine for its version at most once in RECHECK seconds,
and takes no task meanwhile, since the engine has not welcomed it. An agent
without ``--follow`` shuts down and ends with AgentError instead, and someone
upgrades it. So does any agent that the engine refuses for another reason, as
for a wrong farm token.

The end. On SIGTERM, the agent shuts down (shutdown): it stops its
invocation, reports it, and says goodbye. The engine then queues the task
again without waiting for L. The agent does not wait for a pull to end. If
umbra has not answered the question of the GPUs yet, the agent removes its
container.
"""

from collections.abc import Callable
import dataclasses
import logging
import os

import penumbra
from penumbra import exit_status
from penumbra import models
from penumbra.agent import engine as engine_module
from penumbra.agent import gpus as gpus_module
from penumbra.agent import podman as podman_module

log = logging.getLogger("penumbra.agent")

# F and the grace period, in seconds, until the engine's welcome gives those
# of the farm. They are the defaults of the configuration (penumbra.config).
DEFAULT_FENCE = 60.0
DEFAULT_GRACE = 300.0
# How long a step waits for a pull to end, in seconds. It is enough for podman
# to say that the host has the image already, so the container then starts in
# the step that took the task.
PULL_WAIT = 1.0
# How long the agent waits after a question of the GPUs that failed, before it
# asks again, in seconds.
RECHECK = 60.0
# The fault of an invocation whose container does not run, and has no exit
# status.
NO_EXIT_STATUS = (
    "its container has no exit status: it never started, or podman lost track"
    " of it, as when the host goes down"
)


class AgentError(Exception):
    """The engine refused the agent's version, so the agent cannot go on."""


class Upgraded(Exception):
    """The agent moved its tag to the engine's version, and ends, so that
    systemd starts it again on that version."""

    def __init__(self, version: str):
        super().__init__(f"moved to penumbra {version}: starting again")
        self.version = version


@dataclasses.dataclass(frozen=True)
class Host:
    """The host the agent runs on."""

    name: str
    cpus: int
    # How many GPUs the host shows. umbra may not be able to use them all.
    gpus: int
    # In bytes.
    memory: int
    # Its software, as the agent read it when it started.
    system: models.HostSystem | None = None


@dataclasses.dataclass
class Running:
    """An invocation that has a container on the host, running or ended."""

    invocation: int
    # The name of its container.
    name: str
    # Its image, by digest. None when the agent found the container, as it does
    # after a restart.
    image: str | None
    # How many lines of its output the engine holds. None when the agent does
    # not know: it found the container, or its last heartbeat failed.
    held: int | None = None
    # Whether this agent has stopped it.
    stopped: bool = False


@dataclasses.dataclass(frozen=True)
class Pulling:
    """The invocation whose image the host downloads. It has no container."""

    assignment: models.Assignment
    pull: podman_module.Background[None]


@dataclasses.dataclass(frozen=True)
class Upgrading:
    """The download of the penumbra image that the agent moves to."""

    needs: models.HostNeeds
    pull: podman_module.Background[None]


class Agent:
    """An agent. Its caller runs each step."""

    def __init__(
        self,
        engine: engine_module.Engine,
        podman: podman_module.Podman,
        host: Host,
        clock: Callable[[], float],
        exists: Callable[[str], bool] = os.path.isdir,
        follow: str | None = None,
    ):
        """Makes an agent.

        Args:
            engine: The calls of the engine's API for agents.
            podman: The host's containers and images.
            host: The host.
            clock: A clock that never goes back, in seconds.
            exists: Whether a mount is on the host.
            follow: The local tag of the agent's own image, which the agent
                moves to the engine's version. None for an agent that ends
                when the engine refuses its version.
        """
        self._engine = engine
        self._podman = podman
        self._host = host
        self._clock = clock
        self._exists = exists
        self._follow = follow
        # When the agent may try again to move to the engine's version, by
        # its clock.
        self._upgrade_from = clock()
        # The download of the engine's image, while the agent moves to it.
        self._upgrading: Upgrading | None = None
        # The farm's times and mounts. None while the engine does not know
        # the host: before the introduction, and after the engine answers
        # that it has no such host.
        self._welcome: models.Welcome | None = None
        # The farm's grace period, as the engine last gave it. It outlives
        # the welcome, since an agent that the engine no longer knows still
        # stops its invocation with it.
        self._grace = DEFAULT_GRACE
        # When the engine last answered. The agent's start counts as an
        # answer, so an agent that never reaches the engine fences too.
        self._contact = clock()
        self._fenced = False
        # The farm's mounts that the host lacks, as of the last step.
        self._missing: list[str] = []
        # The host's one invocation is in one of these two: in the first until
        # its container starts, and then in the second.
        self._pulling: Pulling | None = None
        self._current: Running | None = None
        # The invocation that the engine counts on the host, by its last
        # answer, and that the host does not have.
        self._absent: int | None = None
        # How many GPUs umbra can use, or None until umbra has said.
        self._gpus: int | None = None
        # The host's devices, as umbra described them, or None until it has,
        # or when umbra's image does not describe them.
        self._devices: models.Devices | None = None
        # Whether the engine has acknowledged the devices: in the introduction
        # or in a heartbeat.
        self._devices_sent = False
        # The question of the GPUs, while umbra has not answered it.
        self._question: podman_module.Background[str] | None = None
        # When the agent may ask, by its clock.
        self._ask_from = clock()
        # The repositories whose images the agent may remove.
        self._repositories: set[str] = set()

    @property
    def period(self) -> float:
        """How long to wait between two steps, in seconds.

        The period is H, or 1 s until the engine sends H.
        """
        return self._welcome.heartbeat if self._welcome else 1.0

    @property
    def fenced(self) -> bool:
        """Whether the agent is fenced: stopped its task, and takes none."""
        return self._fenced

    @property
    def current(self) -> Running | None:
        """The invocation whose container the host runs, if any."""
        return self._current

    def step(self) -> None:
        """Runs one step, as the module describes it.

        Raises:
            AgentError: The engine refused the agent's version, and the agent
                follows no tag.
            Upgraded: The agent moved its tag to the engine's version.
        """
        if self._upgrading is not None:
            # The agent has shut down. It reports what it could not before.
            self._report_exited()
            self._finish_upgrade()
            return
        if self._welcome is None:
            self._introduce()
        # First, since every heartbeat carries it, and the reports send some.
        if self._welcome is not None:
            self._missing = [
                mount
                for mount in self._welcome.mounts
                if not self._exists(mount)
            ]
            self._ask_for_gpus()
        self._report_exited()
        if self._welcome is not None:
            self._beat()
        self._fence()
        if self._welcome is not None:
            self._take()

    def shutdown(self) -> None:
        """Stops the invocation, reports it, and says goodbye.

        umbra writes its checkpoint as it stops. If the engine cannot be
        reached, the container stays. The host's next agent reports it. An
        invocation whose image is still being downloaded never starts.
        """
        if self._question is not None:
            try:
                self._podman.remove(podman_module.QUESTION_CONTAINER)
            except podman_module.PodmanError as error:
                log.warning("cannot end the question of the GPUs: %s", error)
        if self._pulling is not None:
            self._cut_short()
        if self._current is not None and not self._current.stopped:
            self._stop()
        try:
            self._report_exited()
            self._engine.goodbye(self._host.name)
        except (engine_module.Unreachable, engine_module.Refused) as error:
            log.warning("cannot say goodbye to the engine: %s", error)

    def _reached(self) -> None:
        """Records that the engine answered, which ends the fencing."""
        self._contact = self._clock()
        if self._fenced:
            log.info("the engine answers again: taking work again")
        self._fenced = False

    def _introduce(self) -> None:
        """Introduces the host, if the engine can be reached.

        Raises:
            AgentError: The engine refused the agent's version, and the agent
                follows no tag.
            Upgraded: The agent moved its tag to the engine's version.
        """
        try:
            self._welcome = self._engine.introduce(
                models.Introduction(
                    host=self._host.name,
                    version=penumbra.__version__,
                    cpus=self._host.cpus,
                    gpus=self._gpus or 0,
                    memory=self._host.memory,
                    system=self._host.system,
                    devices=self._devices,
                )
            )
        except engine_module.Unreachable as error:
            log.warning("cannot reach the engine: %s", error)
            return
        except engine_module.Refused as error:
            # 409 refuses the agent's version. An engine of another version
            # may also not understand the introduction, and answer 422.
            if self._follow is None or error.status not in (409, 422):
                raise AgentError(error.message) from error
            log.warning("the engine refused the agent: %s", error.message)
            self._follow_engine()
            return
        self._grace = self._welcome.grace
        self._devices_sent = self._devices is not None
        self._reached()
        log.info("introduced %s to the engine", self._host.name)

    def _follow_engine(self) -> None:
        """Moves the agent to the engine's version, as the module says.

        Raises:
            Upgraded: The agent moved its tag to the engine's version.
        """
        if self._clock() < self._upgrade_from:
            return
        self._upgrade_from = self._clock() + RECHECK
        try:
            needs = self._engine.host_needs()
        except (engine_module.Unreachable, engine_module.Refused) as error:
            log.warning("cannot ask the engine for its version: %s", error)
            return
        if needs.version == penumbra.__version__:
            return
        log.info(
            "the engine is penumbra %s, the agent %s: moving to %s",
            needs.version,
            penumbra.__version__,
            needs.image,
        )
        self._grace = needs.grace
        self.shutdown()
        self._upgrading = Upgrading(needs, self._podman.pull(needs.image))
        self._finish_upgrade()

    def _finish_upgrade(self) -> None:
        """Moves the tag once the engine's image has arrived.

        The download goes on beside the steps, as that of a job's image does,
        so that SIGTERM ends the agent meanwhile.

        Raises:
            Upgraded: The agent moved its tag to the engine's version.
        """
        upgrading = self._upgrading
        try:
            if not upgrading.pull.wait(PULL_WAIT):
                return
            self._podman.tag(upgrading.needs.image, self._follow)
        except podman_module.PodmanError as error:
            self._upgrading = None
            self._upgrade_from = self._clock() + RECHECK
            log.warning("cannot move to %s: %s", upgrading.needs.image, error)
            return
        raise Upgraded(upgrading.needs.version)

    def _forget_if_unknown(self, error: engine_module.Refused) -> None:
        """Forgets the welcome if the engine no longer takes the host's calls.

        The agent then introduces the host again. The engine answers 404 when
        it does not know the host, 409 when the host introduced itself to an
        engine of another version, and 422 when it does not understand the
        call, as an engine of another version may not.
        """
        if error.status in (404, 409, 422):
            self._welcome = None

    def _ask_for_gpus(self) -> None:
        """Asks umbra for the host's devices, or looks for its answer.

        It does nothing once umbra has answered. It never waits, since the
        heartbeats go on meanwhile.
        """
        if self._gpus is not None:
            return
        if self._question is None:
            if self._clock() < self._ask_from:
                return
            self._question = self._podman.ask(
                self._welcome.image, gpus_module.ARGUMENTS, self._host.gpus > 0
            )
        try:
            if not self._question.wait(0):
                return
            answer = gpus_module.read(self._question.result)
        except (podman_module.PodmanError, ValueError) as error:
            self._question = None
            self._ask_from = self._clock() + RECHECK
            log.warning(
                "cannot ask umbra for the host's GPUs, so the host takes CPU"
                " jobs only: %s",
                error,
            )
            return
        self._question = None
        self._gpus = answer.usable
        self._devices = answer.devices
        self._devices_sent = False
        log.info("umbra can use %d GPUs of the host", answer.usable)
        for reason in answer.reasons:
            log.warning("umbra cannot use a GPU: %s", reason)

    def _report_exited(self) -> None:
        """Reports each container that does not run, and adopts a running one.

        First, the agent lets go of its invocation if podman does not list the
        container.

        The rest of a container's output goes before its report, even if an
        agent before this one started it. A container without an exit status is
        a fault of the host. The agent removes a reported container once the
        engine acknowledges its report. Until then the container stays, and
        the next step tries again. A running container becomes the current
        invocation, if there is none: an agent before this one started it.
        """
        try:
            containers = self._podman.containers()
        except podman_module.PodmanError as error:
            log.warning("cannot list the containers: %s", error)
            return
        self._let_go_if_removed(containers)
        for container in containers:
            current = (
                self._current is not None
                and self._current.invocation == container.invocation
            )
            if container.running:
                if self._current is None:
                    self._current = Running(
                        container.invocation, container.name, None
                    )
                    log.info(
                        "found invocation %d running", container.invocation
                    )
                continue
            ended = (
                self._current
                if current
                else Running(container.invocation, container.name, None)
            )
            if not self._send_rest(ended):
                continue
            fault = NO_EXIT_STATUS if container.exit_status is None else None
            try:
                self._engine.report(
                    models.Report(
                        host=self._host.name,
                        invocation=container.invocation,
                        exit_status=container.exit_status,
                        fault=fault,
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
            if fault is None:
                log.info(
                    "invocation %d exited with %d",
                    container.invocation,
                    container.exit_status,
                )
            else:
                log.warning("invocation %d: %s", container.invocation, fault)
            self._podman.remove(container.name)
            if current:
                self._current = None

    def _let_go_if_removed(
        self, containers: list[podman_module.Container]
    ) -> None:
        """Lets go of the current invocation if its container is gone.

        The engine still counts the invocation. The agent's heartbeats then
        tell it that the host lacks the invocation, and it ends as lost.

        Args:
            containers: The containers that podman lists.
        """
        if self._current is None or any(
            container.invocation == self._current.invocation
            for container in containers
        ):
            return
        log.warning(
            "invocation %d: someone removed its container %s",
            self._current.invocation,
            self._current.name,
        )
        self._current = None

    def _send_rest(self, ended: Running) -> bool:
        """Sends the output of an exited invocation that the engine lacks.

        The agent sends it before it reports the invocation, since the
        output goes away with the container. If it does not know how much the
        engine holds, it asks first.

        Args:
            ended: The invocation, which this agent or one before it started.

        Returns:
            Whether the report may follow. It may not while the engine cannot
            be reached, since the next step can send the output. It may when
            podman cannot give the output, or the engine refuses it: to wait
            would not help, and the exit status matters more.
        """
        try:
            output = self._podman.logs(ended.name)
        except podman_module.PodmanError as error:
            log.warning("cannot read the output of %s: %s", ended.name, error)
            return True
        try:
            if output and ended.held is None:
                self._send_heartbeat(ended.invocation, ended, output)
            if output[ended.held :]:
                self._send_heartbeat(ended.invocation, ended, output)
        except engine_module.Unreachable:
            return False
        except engine_module.Refused as error:
            log.warning("the engine refused the last output: %s", error.message)
        return True

    def _send_heartbeat(
        self,
        invocation: int | None,
        running: Running | None,
        output: list[str],
    ) -> models.HeartbeatAnswer:
        """Sends a heartbeat, with the output that the engine lacks.

        It carries no output while the agent does not know how much the engine
        holds. The answer says how much that is, and the agent notes it in
        ``running``.

        Args:
            invocation: The invocation that the heartbeat names, if any.
            running: The same invocation, if it has a container.
            output: All that the container printed.

        Returns:
            The engine's orders.

        Raises:
            Unreachable: The engine did not answer.
            Refused: The engine answered with an error.
        """
        lacking: list[str] = []
        if running is not None:
            if running.held is not None:
                lacking = output[running.held :]
            # If the call fails, the engine may hold the new lines or not.
            running.held = None
        answer = self._engine.heartbeat(
            models.Heartbeat(
                host=self._host.name,
                invocation=invocation,
                absent=self._absent,
                output=lacking,
                missing=self._missing,
                gpus=self._gpus or 0,
                devices=None if self._devices_sent else self._devices,
            )
        )
        self._devices_sent = self._devices is not None
        if running is not None:
            running.held = answer.lines
        return answer

    def _beat(self) -> None:
        """Sends a heartbeat, and follows the orders of its answer.

        The heartbeat names the host's invocation, whether its container runs
        or its image is still being downloaded. If the engine counts another
        one on the host, the next heartbeat says that the host lacks it.
        """
        current = self._current
        invocation: int | None = None
        if current is not None:
            invocation = current.invocation
        elif self._pulling is not None:
            invocation = self._pulling.assignment.invocation
        output: list[str] = []
        if current is not None:
            try:
                output = self._podman.logs(current.name)
            except podman_module.PodmanError as error:
                log.warning(
                    "cannot read the output of %s: %s", current.name, error
                )
        try:
            answer = self._send_heartbeat(invocation, current, output)
        except engine_module.Unreachable:
            return
        except engine_module.Refused as error:
            self._forget_if_unknown(error)
            log.warning("the engine refused a heartbeat: %s", error.message)
            return
        self._reached()
        self._note_absent(answer.running, invocation)
        if current is not None:
            if answer.stop and not current.stopped:
                log.info(
                    "stopping invocation %d, as the engine asks",
                    current.invocation,
                )
                self._stop()
                self._report_exited()
        elif self._pulling is not None:
            if answer.stop:
                self._cut_short()
            else:
                self._start_if_pulled()
        self._remove_images(answer.images)

    def _note_absent(self, counted: int | None, named: int | None) -> None:
        """Notes the invocation that the engine counts, if the host lacks it.

        The agent notes nothing while podman does not answer, since a
        container of the invocation may then run unseen.

        Args:
            counted: The invocation that the engine counts on the host.
            named: The invocation that the agent's heartbeat named.
        """
        self._absent = None
        if counted is None or counted == named:
            return
        try:
            containers = self._podman.containers()
        except podman_module.PodmanError as error:
            log.warning("cannot list the containers: %s", error)
            return
        if all(container.invocation != counted for container in containers):
            self._absent = counted

    def _fence(self) -> None:
        """Fences the agent, if the engine has been silent for more than F.

        A fenced agent stops its invocation. It starts nothing until the
        engine answers. If podman cannot stop the container, the next step
        tries again. A download goes on, since it writes nothing into the
        run directory.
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
        """Takes a task and starts its invocation, if the host may take one.

        The host may when it is not fenced, lacks no mount, downloads no image
        for an invocation, and has no container of one, not even one that
        exited and is still to be reported.
        """
        if (
            self._fenced
            or self._pulling is not None
            or self._current is not None
        ):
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
        except engine_module.Unreachable as error:
            log.warning("cannot take a task: %s", error)
            return
        except engine_module.Refused as error:
            self._forget_if_unknown(error)
            log.warning("cannot take a task: %s", error)
            return
        self._reached()
        if assignment is None:
            return
        self._repositories.add(podman_module.repository_of(assignment.image))
        self._pulling = Pulling(assignment, self._podman.pull(assignment.image))
        self._start_if_pulled()
        if self._pulling is not None:
            log.info(
                "downloading %s for invocation %d",
                assignment.image,
                assignment.invocation,
            )

    def _start_if_pulled(self) -> None:
        """Starts the container of the host's invocation, if the download of
        its image has ended.

        The caller calls it right after an answer of the engine that leaves
        the invocation to this host. The agent reports a pull that failed, or
        a container that cannot start, as a fault of the host's own.
        """
        assignment = self._pulling.assignment
        try:
            if not self._pulling.pull.wait(PULL_WAIT):
                return
        except podman_module.PodmanError as error:
            self._pulling = None
            self._fault(assignment, f"cannot pull {assignment.image}: {error}")
            return
        self._pulling = None
        try:
            self._podman.run(
                assignment.invocation,
                assignment.job,
                assignment.task,
                assignment.image,
                assignment.arguments,
                self._welcome.mounts,
                assignment.device_kind == models.DeviceKind.GPU,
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
            held=0,
        )
        log.info(
            "started invocation %d of task %d/%s",
            assignment.invocation,
            assignment.job,
            assignment.task,
        )

    def _cut_short(self) -> None:
        """Ends the invocation whose image is being downloaded.

        Its container never starts, and the agent reports it as suspended. If
        the engine does not acknowledge the report, the agent keeps the
        invocation. The answer to the next heartbeat, if there is one, then
        says to stop it again. After a shutdown there is none, and the engine
        takes the invocation as lost.
        """
        invocation = self._pulling.assignment.invocation
        try:
            self._engine.report(
                models.Report(
                    host=self._host.name,
                    invocation=invocation,
                    exit_status=exit_status.SUSPENDED,
                    started=False,
                )
            )
        except (engine_module.Unreachable, engine_module.Refused) as error:
            log.warning(
                "cannot report that invocation %d stopped: %s",
                invocation,
                error,
            )
            return
        self._pulling = None
        log.info("invocation %d stopped before its container", invocation)

    def _fault(self, assignment: models.Assignment, fault: str) -> None:
        """Reports an invocation that the host could not run, and why."""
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
        """Stops the invocation, and waits until it has ended.

        podman sends SIGTERM, then SIGKILL after the grace period.
        """
        current = self._current
        try:
            self._podman.stop(current.name, self._grace)
        except podman_module.PodmanError as error:
            log.warning("cannot stop %s: %s", current.name, error)
            return
        current.stopped = True

    def _remove_images(self, active: list[str]) -> None:
        """Removes the images that no unfinished job uses.

        The agent touches only the repositories of images that it was given
        to run, or that an unfinished job uses. Other images of the host's
        user stay. So do the image of the host's invocation, and that of the
        farm, in which the agent asks for the GPUs.

        Args:
            active: The images of the unfinished jobs, by digest.
        """
        keep = set(active)
        if self._current is not None and self._current.image:
            keep.add(self._current.image)
        if self._pulling is not None:
            keep.add(self._pulling.assignment.image)
        self._repositories |= {
            podman_module.repository_of(image) for image in active
        }
        try:
            images = self._podman.images()
            farm = self._podman.digest(self._welcome.image)
        except podman_module.PodmanError:
            return
        for image in images:
            if (
                podman_module.repository_of(image) in self._repositories
                and image not in keep
                and image.rpartition("@")[2] != farm
            ):
                try:
                    self._podman.remove_image(image)
                    log.info("removed the image %s, which no job uses", image)
                except podman_module.PodmanError:
                    pass
