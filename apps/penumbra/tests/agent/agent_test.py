# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the agent: what it does with its host's containers, and when.

Everything around the agent is in the test's process, and nothing waits. The
containers are those of a fake podman, which run until the test ends them. Its
downloads end at once, unless the test holds them back. The engine is a farm of
the test, and the test may cut the agent off from it. The clock moves only when
the test moves it.
"""

import json
import unittest
import unittest.mock

from penumbra import models
from penumbra.agent import agent as agent_module
from penumbra.agent import engine as engine_module
from penumbra.agent import podman as podman_module
from penumbra.engine import farm as farm_module
from penumbra.engine import schema
from tests.engine import fixtures


class FakeContainer:
    """A container of the fake podman."""

    def __init__(self, invocation, image, arguments, mounts, gpus):
        self.invocation = invocation
        self.image = image
        self.arguments = arguments
        self.mounts = mounts
        self.gpus = gpus
        self.running = True
        self.exit_status = None
        self.output: list[str] = []


class FakePull:
    """A download of the fake podman, which ends when the test lets it."""

    def __init__(self, podman, image):
        self._podman = podman
        self._image = image

    def wait(self, seconds):
        del seconds  # Unused by the fake, which never waits.
        if self._podman.pulls_held:
            return False
        if self._podman.pull_error:
            raise podman_module.PodmanError(self._podman.pull_error)
        self._podman.images_present.add(self._image)
        return True


class FakePodman:
    """podman, as the agent sees it.

    Its containers run until the test ends them. A call that names a container
    it does not have fails, as podman's does.
    """

    def __init__(self):
        self.containers_by_name: dict[str, FakeContainer] = {}
        self.images_present: set[str] = set()
        # The tags of the images that have one.
        self.tags: dict[str, str] = {}
        # The image and arguments of each question to umbra, and how umbra
        # answers it: not yet, with an error, or with a line.
        self.questions: list[tuple[str, tuple[str, ...]]] = []
        # Whether each question's container got the host's GPUs.
        self.question_gpus: list[bool] = []
        self.answer_held = False
        self.answer_error: str | None = None
        self.answer = devices_line(1)
        # The names of the containers that the agent removed.
        self.removed: list[str] = []
        # Whether the downloads go on, or else end.
        self.pulls_held = False
        self.pull_error: str | None = None
        self.run_error: str | None = None
        # The exit status of a container on SIGTERM, where umbra suspends.
        self.on_stop = 75
        self.stops: list[str] = []
        # The grace period of each stop, in seconds.
        self.graces: list[float] = []
        # Each image that the agent gave a name, and the name.
        self.tagged: list[tuple[str, str]] = []
        self.tag_error: str | None = None

    def pull(self, image):
        return FakePull(self, image)

    def run(self, invocation, job, task, image, arguments, mounts, gpus):
        del job, task  # Unused by the fake.
        if self.run_error:
            raise podman_module.PodmanError(self.run_error)
        self.containers_by_name[podman_module.container_name(invocation)] = (
            FakeContainer(
                invocation, image, list(arguments), list(mounts), gpus
            )
        )

    def containers(self):
        return [
            podman_module.Container(
                name, c.invocation, c.running, c.exit_status
            )
            for name, c in self.containers_by_name.items()
        ]

    def _container(self, name):
        if name not in self.containers_by_name:
            raise podman_module.PodmanError(f"no container {name}")
        return self.containers_by_name[name]

    def logs(self, name):
        return list(self._container(name).output)

    def stop(self, name, grace):
        container = self._container(name)
        self.stops.append(name)
        self.graces.append(grace)
        # umbra prints that it suspended as it exits.
        container.output.append("Suspended")
        self.exit(name, self.on_stop)

    def remove(self, name):
        self.removed.append(name)
        self.containers_by_name.pop(name, None)

    def images(self):
        return sorted(self.images_present)

    def digest(self, image):
        for present in self.images_present:
            if image in (present, self.tags.get(present)):
                return present.partition("@")[2]
        return None

    def ask(self, image, arguments, gpus=True):
        self.questions.append((image, tuple(arguments)))
        self.question_gpus.append(gpus)
        return FakeQuestion(self)

    def remove_image(self, image):
        self.images_present.discard(image)

    def tag(self, image, target):
        if self.tag_error:
            raise podman_module.PodmanError(self.tag_error)
        self.tagged.append((image, target))

    def exit(self, name, status):
        """Ends a container with an exit status.

        A status of None stands for a container that never started.
        """
        container = self.containers_by_name[name]
        container.running = False
        container.exit_status = status


class FakeQuestion:
    """The question of the host's GPUs, which umbra answers as the test sets."""

    def __init__(self, podman):
        self._podman = podman

    def wait(self, seconds):
        del seconds  # Unused by the fake, which never waits.
        if self._podman.answer_held:
            return False
        if self._podman.answer_error:
            raise podman_module.PodmanError(self._podman.answer_error)
        return True

    @property
    def result(self):
        return self._podman.answer


def devices_line(usable: int, *reasons: str, hardware: bool = True) -> str:
    """Returns the line of ``umbra devices --json`` of a host.

    The host has one CPU node, and a GPU for each usable one and each reason.

    Args:
        usable: How many GPUs umbra can use.
        *reasons: Why umbra cannot use each of the others.
        hardware: Whether the line describes the hardware, as an umbra image
            of an older release does not.
    """
    devices = [{"name": "cpu0", "kind": "cpu"}]
    devices += [{"name": f"gpu{i}", "kind": "gpu"} for i in range(usable)]
    line = {
        "devices": devices,
        "unusable_gpus": [
            {"name": "RTX", "reason": reason} for reason in reasons
        ],
        "gpu_error": None,
    }
    if hardware:
        gpus = [gpu(i, f"gpu{i}") for i in range(usable)]
        gpus += [
            gpu(usable + i, None, reason) for i, reason in enumerate(reasons)
        ]
        line |= {"cpus": [CPU0], "gpus": gpus, "driver": "580.82"}
    return json.dumps(line)


# The CPU node of devices_line, as umbra describes it.
CPU0 = {
    "name": "cpu0",
    "model": "AMD EPYC 9354",
    "numa_node": 0,
    "cores": 8,
    "threads": 16,
    "memory_bytes": 1 << 30,
    "cache_line_bytes": 64,
    "core_groups": [
        {
            "cores": 8,
            "caches": [
                {
                    "name": "L2",
                    "size_bytes": 1 << 20,
                    "cores_per_instance": 1,
                    "instances": 8,
                }
            ],
        }
    ],
}


def gpu(ordinal: int, name: str | None, reason: str | None = None) -> dict:
    """Returns a GPU of devices_line, as umbra describes it.

    Args:
        ordinal: Its CUDA ordinal.
        name: Its device name; None for one that umbra cannot use.
        reason: Why umbra cannot use it, for one that it cannot.
    """
    return {
        "name": name,
        "ordinal": ordinal,
        "product": "NVIDIA RTX 6000 Ada",
        "compute_capability": "8.9",
        "memory_bytes": 48 << 30,
        "numa_node": 0,
        "usable": reason is None,
        "reason": reason,
    }


class FakeEngine:
    """The calls of the agents' API, made on a farm, unless cut off."""

    def __init__(self, farm):
        self.farm = farm
        self.reachable = True
        # The version of an engine that replaced the farm's, as in an
        # upgrade, which refuses the agent. None for the farm's own.
        self.version: str | None = None
        # Whether the call of what a host needs reaches the engine.
        self.needs_reachable = True

    def _reach(self, call, *arguments):
        if not self.reachable:
            raise engine_module.Unreachable("cut off")
        if self.version is not None and call in (
            self.farm.introduce,
            self.farm.heartbeat,
            self.farm.take,
        ):
            raise engine_module.Refused(
                409,
                f"the agent of h1 is of another version than {self.version}",
            )
        try:
            return call(*arguments)
        except farm_module.FarmError as error:
            raise engine_module.Refused(error.status, error.message) from error

    def introduce(self, introduction):
        return self._reach(self.farm.introduce, introduction)

    def heartbeat(self, beat):
        return self._reach(self.farm.heartbeat, beat)

    def take(self, host):
        return self._reach(self.farm.take, host)

    def report(self, report):
        return self._reach(self.farm.report, report)

    def goodbye(self, host):
        return self._reach(self.farm.goodbye, host)

    def host_needs(self):
        if not self.reachable or not self.needs_reachable:
            raise engine_module.Unreachable("cut off")
        needs = self.farm.host_needs()
        if self.version is None:
            return needs
        return needs.model_copy(
            update={
                "version": self.version,
                "image": f"ghcr.io/sergioffpc/penumbra:{self.version}",
            }
        )


class AgentTestCase(fixtures.FarmTestCase):
    """A test with an agent of host h1, over a fake podman and engine."""

    def setUp(self):
        super().setUp()
        self.podman = FakePodman()
        self.engine = FakeEngine(self.farm)
        self.mounts = set(self.configuration.mounts)
        self.agent = self.new_agent()

    def new_agent(
        self, gpus: int = 1, follow: str | None = None
    ) -> agent_module.Agent:
        """Returns a new agent of h1, as one that starts.

        Args:
            gpus: How many GPUs the host shows.
            follow: The local tag that the agent moves to the engine's
                version, if any.
        """
        return agent_module.Agent(
            self.engine,
            self.podman,
            agent_module.Host(name="h1", cpus=8, gpus=gpus, memory=1 << 30),
            self.clock,
            exists=lambda mount: mount in self.mounts,
            follow=follow,
        )

    def container(self) -> FakeContainer:
        """Returns the one container of the host."""
        self.assertEqual(len(self.podman.containers_by_name), 1)
        return next(iter(self.podman.containers_by_name.values()))

    def name(self) -> str:
        """Returns the name of the host's one container."""
        return podman_module.container_name(self.container().invocation)


class InvocationTest(AgentTestCase):
    """An invocation, from the container's start to its removal."""

    def test_an_invocation_runs_reports_and_is_removed(self):
        """An invocation runs, sends its output, is reported, then removed.

        The container runs the job's image with the task's frames and the farm's
        mounts. Its three lines of output reach the engine, the last after it
        exits. Its exit with 0 completes the task.
        """
        job = self.farm.submit(fixtures.job(frames=(1,))).id
        self.agent.step()
        container = self.container()
        self.assertEqual(container.image, fixtures.IMAGE)
        self.assertEqual(container.arguments[:2], ["render", "--frames=1..1"])
        self.assertEqual(sorted(container.mounts), sorted(self.mounts))
        container.output += ["line 1", "line 2"]
        self.agent.step()
        container.output.append("line 3")
        self.podman.exit(self.name(), 0)
        self.agent.step()
        self.assertEqual(self.podman.containers_by_name, {})
        self.assertEqual(self.state(job, "1-1"), models.TaskState.COMPLETED)
        invocation = self.farm.invocations(job)[0].id
        self.assertEqual(
            self.farm.output.read(invocation).decode(),
            "line 1\nline 2\nline 3\n",
        )

    def test_an_order_to_stop_suspends_the_invocation(self):
        """An order to stop suspends the invocation.

        After the job is stopped, the next heartbeat's answer stops the
        container. umbra's last line reaches the engine, and the task is
        stopped.
        """
        job = self.farm.submit(fixtures.job(frames=(1,))).id
        self.agent.step()
        self.farm.stop_job(job)
        self.agent.step()
        self.assertEqual(len(self.podman.stops), 1)
        invocation = self.farm.invocations(job)[0].id
        self.assertIn("Suspended", self.farm.output.read(invocation).decode())
        self.assertEqual(self.state(job, "1-1"), models.TaskState.STOPPED)
        self.assertEqual(self.podman.containers_by_name, {})

    def test_a_pull_that_fails_is_the_hosts_fault(self):
        """A pull that fails is the host's fault, and queues the task again.

        The invocation faults with podman's message, and no container starts.
        """
        job = self.farm.submit(fixtures.job(frames=(1,))).id
        self.podman.pull_error = "manifest unknown"
        self.agent.step()
        self.assertEqual(self.podman.containers_by_name, {})
        invocation = self.farm.invocations(job)[0]
        self.assertEqual(invocation.state, models.InvocationState.FAULTED)
        self.assertIn("manifest unknown", invocation.fault)
        self.assertEqual(self.state(job, "1-1"), models.TaskState.QUEUED)

    def test_images_no_active_job_uses_are_removed(self):
        """The agent removes the images that no unfinished job uses.

        Once the job completes, neither its image nor an older one of the same
        repository stays.
        """
        job = self.farm.submit(fixtures.job(frames=(1,))).id
        old = fixtures.IMAGE.replace("0" * 64, "1" * 64)
        self.podman.images_present.add(old)
        self.agent.step()
        self.podman.exit(self.name(), 0)
        self.agent.step()
        self.agent.step()
        self.assertEqual(self.podman.images_present, set())
        self.assertEqual(self.state(job, "1-1"), models.TaskState.COMPLETED)


class GpuTest(AgentTestCase):
    """Which GPUs the agent tells the engine of, and who gets them."""

    def gpus(self) -> int:
        """Returns how many GPUs the engine thinks that h1 has."""
        return self.farm.hosts()[0].gpus

    def test_the_engine_hears_of_the_gpus_that_umbra_can_use(self):
        """The agent asks umbra once, in the farm's image.

        A task of a GPU job then gets the GPUs, and that of a CPU job does
        not.
        """
        self.podman.answer = devices_line(2)
        self.agent.step()
        self.agent.step()
        self.assertEqual(self.gpus(), 2)
        self.assertEqual(
            self.podman.questions,
            [(self.configuration.image, ("devices", "--json"))],
        )
        for kind, gpus in (("gpu", True), ("cpu", False)):
            self.farm.submit(
                fixtures.job(kind, (1,), device_kind=models.DeviceKind(kind))
            )
            self.agent.step()
            self.assertEqual(self.container().gpus, gpus)
            self.podman.exit(self.name(), 0)
            self.agent.step()

    def test_a_host_whose_gpus_umbra_cannot_use_takes_cpu_tasks(self):
        """A host whose GPUs umbra cannot use reports none.

        It logs why, leaves the GPU job alone, and takes the CPU job.
        """
        self.podman.answer = devices_line(0, "older than sm_120")
        self.farm.submit(
            fixtures.job("a", (1,), device_kind=models.DeviceKind.GPU)
        )
        cpu = self.farm.submit(fixtures.job("b", (1,))).id
        with self.assertLogs("penumbra.agent", "WARNING") as logged:
            self.agent.step()
        self.assertIn("older than sm_120", "\n".join(logged.output))
        self.agent.step()
        self.assertEqual(self.gpus(), 0)
        self.assertEqual(
            self.container().invocation, self.farm.invocations(cpu)[0].id
        )

    def test_a_host_that_shows_no_gpu_asks_without_gpus(self):
        """A host that shows no GPU asks umbra too, for its CPU nodes.

        The question's container gets no GPU, and umbra finds none.
        """
        self.agent = self.new_agent(gpus=0)
        self.podman.answer = devices_line(0)
        self.agent.step()
        self.agent.step()
        self.assertEqual(self.gpus(), 0)
        self.assertEqual(self.podman.question_gpus, [False])
        self.assertEqual(self.farm.hosts()[0].devices.cpus[0].name, "cpu0")

    def test_the_heartbeats_go_on_during_the_question(self):
        """The host has 0 GPUs and beats while umbra has not answered."""
        self.podman.answer_held = True
        steps = round(
            2 * self.configuration.loss / self.configuration.heartbeat
        )
        for _ in range(steps):
            self.clock.advance(self.configuration.heartbeat)
            self.agent.step()
            self.farm.sweep()
        host = self.farm.hosts()[0]
        self.assertTrue(host.online)
        self.assertEqual(host.gpus, 0)
        self.podman.answer_held = False
        self.agent.step()
        self.assertEqual(self.gpus(), 1)
        self.assertEqual(len(self.podman.questions), 1)

    def test_a_question_that_fails_is_logged_and_asked_again(self):
        """A failed question leaves 0 GPUs, a line in the log, and a retry.

        podman may fail, or umbra may answer with something else than its
        devices. The retry comes after RECHECK seconds, and corrects the count.
        """
        for error, answer, message in (
            ("manifest unknown", "", "manifest unknown"),
            (None, "Usage: umbra", "no list of devices"),
        ):
            self.podman.answer_error = error
            self.podman.answer = answer
            with self.assertLogs("penumbra.agent", "WARNING") as logged:
                self.agent.step()
            self.assertIn(message, "\n".join(logged.output))
            self.assertEqual(self.gpus(), 0)
            self.clock.advance(agent_module.RECHECK - 1)
            asked = len(self.podman.questions)
            self.agent.step()
            self.assertEqual(len(self.podman.questions), asked)
            self.clock.advance(1)
        self.podman.answer = devices_line(1)
        self.agent.step()
        self.assertEqual(self.gpus(), 1)

    def test_a_new_introduction_keeps_the_count(self):
        """An engine that forgot the host hears the count at once."""
        self.agent.step()
        with self.database.begin() as connection:
            connection.execute(schema.hosts.delete())
        self.agent.step()
        self.agent.step()
        self.assertEqual(self.gpus(), 1)
        self.assertEqual(len(self.podman.questions), 1)

    def test_the_farms_image_stays(self):
        """The clean-up keeps the farm's image, though no job uses it."""
        farm = fixtures.IMAGE.replace("0" * 64, "2" * 64)
        self.podman.images_present.add(farm)
        self.podman.tags[farm] = self.configuration.image
        self.farm.submit(fixtures.job(frames=(1,)))
        self.agent.step()
        self.podman.exit(self.name(), 0)
        self.agent.step()
        self.agent.step()
        self.assertEqual(self.podman.images_present, {farm})

    def test_a_shutdown_removes_the_container_of_the_question(self):
        """An agent that stops leaves no container of a question behind."""
        self.podman.answer_held = True
        self.agent.step()
        self.agent.shutdown()
        self.assertEqual(
            self.podman.removed, [podman_module.QUESTION_CONTAINER]
        )


class DevicesTest(AgentTestCase):
    """The host's devices and software, which the engine keeps."""

    def host(self) -> models.HostView:
        """Returns h1, as the engine holds it."""
        return self.farm.hosts()[0]

    def beats(self) -> list[models.Heartbeat]:
        """Records the heartbeats that the agent sends after the call."""
        beats: list[models.Heartbeat] = []
        heartbeat = self.engine.heartbeat

        def record(beat):
            beats.append(beat)
            return heartbeat(beat)

        self.engine.heartbeat = record
        return beats

    def test_the_engine_keeps_the_devices_that_umbra_describes(self):
        """umbra's whole answer reaches the engine.

        It holds the CPU node with its caches, every GPU with why umbra
        cannot use one, and the driver.
        """
        self.podman.answer = devices_line(1, "older than sm_120")
        self.agent.step()
        devices = self.host().devices
        self.assertEqual(
            devices.model_dump(mode="json"),
            {
                "cpus": [CPU0],
                "gpus": [gpu(0, "gpu0"), gpu(1, None, "older than sm_120")],
                "driver": "580.82",
                "gpu_error": None,
            },
        )

    def test_the_devices_go_once_in_the_heartbeats(self):
        """The first heartbeat after umbra's answer carries the devices.

        The next ones carry none, and the engine keeps them.
        """
        beats = self.beats()
        self.agent.step()
        self.agent.step()
        self.assertIsNotNone(beats[0].devices)
        self.assertIsNone(beats[1].devices)
        self.assertIsNotNone(self.host().devices)

    def test_devices_unknown_to_an_older_umbra_stay_unknown(self):
        """An umbra image that does not describe the hardware gives the count
        of GPUs alone, and the devices stay unknown."""
        self.podman.answer = devices_line(2, hardware=False)
        self.agent.step()
        self.assertEqual(self.host().gpus, 2)
        self.assertIsNone(self.host().devices)

    def test_devices_in_another_form_stay_unknown(self):
        """An umbra image that describes the hardware in a form that this
        penumbra does not read gives the count of GPUs all the same."""
        line = json.loads(devices_line(2))
        line["cpus"] = [{"name": "cpu0"}]
        self.podman.answer = json.dumps(line)
        self.agent.step()
        self.assertEqual(self.host().gpus, 2)
        self.assertIsNone(self.host().devices)

    def test_the_introduction_gives_the_software(self):
        """The software that the agent read as it started reaches the engine."""
        system = models.HostSystem(
            podman="5.4.2",
            os="ubuntu",
            release="26.04",
            kernel="6.17.0",
            started=1_700_000_000.0,
        )
        self.agent = agent_module.Agent(
            self.engine,
            self.podman,
            agent_module.Host(
                name="h1", cpus=8, gpus=1, memory=1 << 30, system=system
            ),
            self.clock,
            exists=lambda mount: mount in self.mounts,
        )
        self.agent.step()
        self.assertEqual(self.host().system, system)

    def test_a_new_introduction_gives_the_devices(self):
        """An engine that forgot the host hears its devices as it hears of
        the host again, and umbra is not asked again."""
        self.agent.step()
        with self.database.begin() as connection:
            connection.execute(schema.hosts.delete())
        beats = self.beats()
        self.agent.step()
        self.agent.step()
        self.assertIsNotNone(self.host().devices)
        self.assertTrue(all(beat.devices is None for beat in beats))
        self.assertEqual(len(self.podman.questions), 1)


class PullTest(AgentTestCase):
    """An invocation whose image is still being downloaded."""

    def setUp(self):
        """Has h1 take the task of a job, and holds back its download."""
        super().setUp()
        self.podman.pulls_held = True
        self.job = self.farm.submit(fixtures.job(frames=(1,))).id
        self.agent.step()

    def test_a_pull_longer_than_l_keeps_its_invocation(self):
        """A pull longer than L keeps its invocation.

        The heartbeats go on during the pull, so the engine never takes the
        host for lost. Once the pull ends, the container of the same
        invocation starts.
        """
        steps = round(
            2 * self.configuration.loss / self.configuration.heartbeat
        )
        for _ in range(steps):
            self.clock.advance(self.configuration.heartbeat)
            self.agent.step()
            self.farm.sweep()
        self.assertEqual(self.podman.containers_by_name, {})
        self.podman.pulls_held = False
        self.agent.step()
        invocations = self.farm.invocations(self.job)
        self.assertEqual(
            [invocation.id for invocation in invocations],
            [self.container().invocation],
        )
        self.assertEqual(invocations[0].state, models.InvocationState.RUNNING)

    def test_a_pull_that_fails_late_is_the_hosts_fault(self):
        """A pull that fails after some steps is still the host's fault."""
        self.agent.step()
        self.podman.pulls_held = False
        self.podman.pull_error = "no space left on device"
        self.agent.step()
        invocation = self.farm.invocations(self.job)[0]
        self.assertEqual(invocation.state, models.InvocationState.FAULTED)
        self.assertIn("no space left on device", invocation.fault)

    def test_a_task_stopped_during_the_pull_starts_no_container(self):
        """A task that is stopped during the pull starts no container.

        The task is stopped while the pull still runs. It counts no fault of
        the host, which takes the next task at once.
        """
        self.farm.stop_job(self.job)
        following = self.farm.submit(fixtures.job("shot020", frames=(1,))).id
        self.agent.step()
        self.assertEqual(self.state(self.job, "1-1"), models.TaskState.STOPPED)
        self.assertEqual(
            self.farm.invocations(self.job)[0].state,
            models.InvocationState.EXITED,
        )
        self.podman.pulls_held = False
        self.agent.step()
        self.assertEqual(
            self.container().invocation, self.farm.invocations(following)[0].id
        )

    def test_a_stop_during_the_pull_keeps_the_hosts_faults(self):
        """A stop during the pull leaves the host's count of faults alone.

        The host faults twice in one step: its pull fails, and so does the
        one of the task that it takes next. The pull after that is stopped.
        No umbra ran, so the stop does not show that the host can run one.
        With K at 3, one more fault quarantines the host.
        """
        self.podman.pull_error = "no space left on device"
        self.podman.pulls_held = False
        self.agent.step()
        self.podman.pulls_held = True
        self.agent.step()
        self.farm.stop_job(self.job)
        self.agent.step()
        self.assertEqual(self.state(self.job, "1-1"), models.TaskState.STOPPED)
        self.podman.pulls_held = False
        self.farm.submit(fixtures.job("shot020", frames=(1,)))
        self.assertEqual(self.farm.hosts()[0].state, models.HostState.ENABLED)
        self.agent.step()
        self.assertEqual(
            self.farm.hosts()[0].state, models.HostState.QUARANTINED
        )

    def test_a_stop_whose_report_is_lost_is_reported_again(self):
        """A stop during the pull is reported until the engine hears of it."""
        self.farm.stop_job(self.job)
        with unittest.mock.patch.object(
            self.engine, "report", side_effect=engine_module.Unreachable("lost")
        ):
            self.agent.step()
        self.assertEqual(self.state(self.job, "1-1"), models.TaskState.RUNNING)
        self.podman.pulls_held = False
        self.agent.step()
        self.assertEqual(self.state(self.job, "1-1"), models.TaskState.STOPPED)
        self.assertEqual(self.podman.containers_by_name, {})

    def test_an_invocation_lost_during_the_pull_starts_no_container(self):
        """An invocation that the engine lost during the pull never starts.

        The host is cut off for longer than L, and another host takes the
        task. The pull ends, and the engine answers again. The host starts no
        container, and leaves the other host's invocation alone.
        """
        self.engine.reachable = False
        self.clock.advance(self.configuration.loss + 1)
        self.agent.step()
        self.farm.sweep()
        self.introduce("h2")
        other = self.take("h2")
        self.podman.pulls_held = False
        self.agent.step()
        self.engine.reachable = True
        self.agent.step()
        self.assertEqual(self.podman.containers_by_name, {})
        self.assertEqual(self.farm.task(self.job, "1-1").host, "h2")
        self.assertEqual(
            self.farm.invocation(other.invocation).state,
            models.InvocationState.RUNNING,
        )

    def test_a_pull_that_ends_during_a_cut_waits_for_the_engine(self):
        """A pull that ends while the engine is silent starts no container.

        The container starts once the engine answers that the invocation is
        still the host's, even if the agent was fenced meanwhile.
        """
        self.engine.reachable = False
        self.podman.pulls_held = False
        self.agent.step()
        self.assertEqual(self.podman.containers_by_name, {})
        self.clock.advance(self.configuration.fence + 1)
        self.agent.step()
        self.assertTrue(self.agent.fenced)
        self.assertEqual(self.podman.containers_by_name, {})
        self.engine.reachable = True
        self.agent.step()
        self.assertEqual(
            self.container().invocation, self.farm.invocations(self.job)[0].id
        )

    def test_shutdown_during_the_pull_queues_the_task_again(self):
        """Shutdown during the pull queues the task again, and does not wait
        for the pull.
        """
        self.agent.shutdown()
        self.assertEqual(self.state(self.job, "1-1"), models.TaskState.QUEUED)
        self.assertFalse(self.farm.hosts()[0].online)
        self.assertEqual(self.podman.containers_by_name, {})


class StrandedTest(AgentTestCase):
    """An invocation that the engine counts as running on a host without it."""

    def setUp(self):
        super().setUp()
        self.job = self.farm.submit(fixtures.job(frames=(1,))).id

    def assert_lost_and_taken_again(self, agent: agent_module.Agent) -> None:
        """Checks that two more steps lose the invocation and start another.

        The task is queued again with no retry counted, and the host, which
        is free, takes it at once.
        """
        stranded = self.farm.invocations(self.job)[0]
        self.assertEqual(stranded.state, models.InvocationState.RUNNING)
        agent.step()
        agent.step()
        first, again = self.farm.invocations(self.job)
        self.assertEqual(first.id, stranded.id)
        self.assertEqual(first.state, models.InvocationState.LOST)
        self.assertEqual(again.state, models.InvocationState.RUNNING)
        self.assertEqual(self.container().invocation, again.id)
        self.assertEqual(self.farm.task(self.job, "1-1").attempts, 0)

    def test_a_lost_answer_of_take_queues_the_task_again(self):
        """A task whose assignment never reaches the agent is queued again."""

        def take_and_lose_the_answer(host):
            self.farm.take(host)
            raise engine_module.Unreachable("lost")

        with unittest.mock.patch.object(
            self.engine, "take", side_effect=take_and_lose_the_answer
        ):
            self.agent.step()
        self.assert_lost_and_taken_again(self.agent)

    def test_a_lost_report_of_a_fault_queues_the_task_again(self):
        """A task whose fault never reaches the engine is queued again."""
        self.podman.pull_error = "no space left on device"
        with unittest.mock.patch.object(
            self.engine, "report", side_effect=engine_module.Unreachable("lost")
        ):
            self.agent.step()
        self.podman.pull_error = None
        self.assert_lost_and_taken_again(self.agent)

    def test_an_agent_killed_during_the_pull_queues_the_task_again(self):
        """A task whose agent dies before its container exists is queued again.

        The next agent finds no container.
        """
        self.podman.pulls_held = True
        self.agent.step()
        self.podman.pulls_held = False
        self.assert_lost_and_taken_again(self.new_agent())

    def test_a_stopped_task_does_not_return_to_the_queue(self):
        """A stranded invocation whose task someone stopped ends it stopped."""
        self.podman.pulls_held = True
        self.agent.step()
        self.farm.stop_job(self.job)
        restarted = self.new_agent()
        restarted.step()
        restarted.step()
        self.assertEqual(self.state(self.job, "1-1"), models.TaskState.STOPPED)
        self.assertIsNotNone(self.farm.job(self.job).finished)

    def test_a_restart_that_cannot_list_containers_keeps_the_invocation(self):
        """An agent that cannot ask podman does not give up a container.

        The container still runs, and the agent adopts it once podman answers.
        """
        self.agent.step()
        restarted = self.new_agent()
        with unittest.mock.patch.object(
            self.podman,
            "containers",
            side_effect=podman_module.PodmanError("busy"),
        ):
            for _ in range(3):
                restarted.step()
        restarted.step()
        (invocation,) = self.farm.invocations(self.job)
        self.assertEqual(invocation.state, models.InvocationState.RUNNING)
        self.assertEqual(restarted.current.invocation, invocation.id)

    def test_an_exit_whose_report_is_lost_after_a_restart_is_kept(self):
        """An exit status that the engine has not heard of yet is not lost.

        umbra ended between the two agents. The heartbeats of the second reach
        the engine before its report does, and the task still completes.
        """
        self.agent.step()
        self.podman.exit(self.name(), 0)
        restarted = self.new_agent()
        with unittest.mock.patch.object(
            self.engine, "report", side_effect=engine_module.Unreachable("lost")
        ):
            for _ in range(3):
                restarted.step()
        restarted.step()
        self.assertEqual(
            self.state(self.job, "1-1"), models.TaskState.COMPLETED
        )


class RemovedContainerTest(AgentTestCase):
    """An invocation whose container someone removed under a live agent."""

    def setUp(self):
        """Has h1 run the task of a job."""
        super().setUp()
        self.job = self.farm.submit(fixtures.job(frames=(1,))).id
        self.agent.step()

    def test_a_removed_container_queues_the_task_again(self):
        """A task whose container was removed is queued again.

        The invocation ends as lost and counts no retry. The host is free, and
        takes the task again. The agent's log names the invocation.
        """
        removed = self.container().invocation
        self.podman.remove(self.name())
        with self.assertLogs("penumbra.agent", "WARNING") as logged:
            self.agent.step()
        self.assertIn(f"invocation {removed}", "\n".join(logged.output))
        self.agent.step()
        first, again = self.farm.invocations(self.job)
        self.assertEqual(first.id, removed)
        self.assertEqual(first.state, models.InvocationState.LOST)
        self.assertEqual(self.container().invocation, again.id)
        self.assertEqual(self.farm.task(self.job, "1-1").attempts, 0)

    def test_a_stopped_task_does_not_return_to_the_queue(self):
        """A stopped task whose container was removed ends stopped."""
        self.farm.stop_job(self.job)
        self.podman.remove(self.name())
        for _ in range(3):
            self.agent.step()
        self.assertEqual(self.state(self.job, "1-1"), models.TaskState.STOPPED)
        self.assertEqual(len(self.farm.invocations(self.job)), 1)
        self.assertEqual(self.podman.containers_by_name, {})

    def test_a_podman_that_does_not_answer_loses_no_invocation(self):
        """The agent keeps its invocation while podman does not answer.

        The container runs all the while. Once podman answers, it exits, and
        its task completes.
        """
        with unittest.mock.patch.object(
            self.podman,
            "containers",
            side_effect=podman_module.PodmanError("busy"),
        ):
            for _ in range(3):
                self.agent.step()
        self.agent.step()
        self.podman.exit(self.name(), 0)
        self.agent.step()
        (invocation,) = self.farm.invocations(self.job)
        self.assertEqual(invocation.state, models.InvocationState.EXITED)
        self.assertEqual(
            self.state(self.job, "1-1"), models.TaskState.COMPLETED
        )

    def test_a_container_removed_while_the_engine_is_silent_is_lost(self):
        """A container removed during a cut is lost once the engine answers."""
        self.engine.reachable = False
        self.podman.remove(self.name())
        self.agent.step()
        self.assertIsNone(self.agent.current)
        self.engine.reachable = True
        self.agent.step()
        self.agent.step()
        first, again = self.farm.invocations(self.job)
        self.assertEqual(first.state, models.InvocationState.LOST)
        self.assertEqual(self.container().invocation, again.id)

    def test_shutdown_after_a_removal_queues_the_task_again(self):
        """Shutdown says goodbye even if the container was removed.

        The next sweep of the engine takes the invocation as lost.
        """
        self.podman.remove(self.name())
        self.agent.shutdown()
        self.farm.sweep()
        self.assertEqual(self.state(self.job, "1-1"), models.TaskState.QUEUED)
        self.assertFalse(self.farm.hosts()[0].online)


class FencingTest(AgentTestCase):
    """An agent that is cut off from the engine stops its own task."""

    def test_an_agent_cut_off_for_f_fences_itself(self):
        """An agent cut off for longer than F stops its invocation.

        One second before F, nothing happens. One second after F, the agent
        stops the container. Once the engine answers again, the agent reports
        the 75, and takes the task again with no retry counted.
        """
        job = self.farm.submit(fixtures.job(frames=(1, 2))).id
        self.agent.step()
        self.engine.reachable = False
        self.clock.advance(self.configuration.fence - 1)
        self.agent.step()
        self.assertFalse(self.agent.fenced)
        self.assertEqual(self.podman.stops, [])
        self.clock.advance(2)
        self.agent.step()
        self.assertTrue(self.agent.fenced)
        self.assertEqual(len(self.podman.stops), 1)
        self.engine.reachable = True
        self.agent.step()
        self.assertFalse(self.agent.fenced)
        first, again = self.farm.invocations(job)
        self.assertEqual(first.exit_status, 75)
        self.assertEqual((again.task, again.host), ("1-1", "h1"))
        self.assertEqual(self.farm.task(job, "1-1").attempts, 0)


class UpgradeTest(AgentTestCase):
    """An agent follows the engine's version."""

    TAG = "localhost/penumbra-agent:current"
    IMAGE = "ghcr.io/sergioffpc/penumbra:9.9.9"

    def setUp(self):
        super().setUp()
        self.agent = self.new_agent(follow=self.TAG)
        self.job = self.farm.submit(fixtures.job(frames=(1, 2))).id
        self.agent.step()
        self.container()

    def test_a_refusal_of_its_version_moves_the_agent_to_the_engines(self):
        """A refusal of its version stops the task, moves the tag, and ends.

        The engine is upgraded under the agent, and refuses its heartbeat.
        The agent introduces itself again, and is refused. It stops the
        container with the grace period, and the task goes back into the
        queue. It pulls the engine's image, moves its tag to it, and ends
        with Upgraded.
        """
        self.engine.version = "9.9.9"
        self.agent.step()
        with self.assertRaises(agent_module.Upgraded) as upgraded:
            self.agent.step()
        self.assertEqual(upgraded.exception.version, "9.9.9")
        self.assertEqual(self.podman.graces, [self.configuration.grace])
        self.assertEqual(self.podman.containers_by_name, {})
        self.assertEqual(self.state(self.job, "1-1"), models.TaskState.QUEUED)
        self.assertIn(self.IMAGE, self.podman.images_present)
        self.assertEqual(self.podman.tagged, [(self.IMAGE, self.TAG)])

    def test_an_engine_it_cannot_reach_changes_nothing(self):
        """An agent that cannot ask the engine for its version stays as it is.

        Its container goes on, and it pulls and tags nothing.
        """
        self.engine.version = "9.9.9"
        self.engine.needs_reachable = False
        for _ in range(3):
            self.agent.step()
        self.assertEqual(self.podman.stops, [])
        self.assertTrue(self.container().running)
        self.assertEqual(self.podman.tagged, [])
        self.assertNotIn(self.IMAGE, self.podman.images_present)

    def test_a_tag_that_fails_is_tried_again_later(self):
        """A tag that fails leaves the agent running, without a task.

        The agent has stopped its task. It tries again after RECHECK, and then
        ends with Upgraded.
        """
        self.engine.version = "9.9.9"
        self.podman.tag_error = "no space left"
        self.agent.step()
        self.agent.step()
        self.assertEqual(len(self.podman.stops), 1)
        self.podman.tag_error = None
        self.agent.step()
        self.assertEqual(self.podman.tagged, [])
        self.clock.advance(agent_module.RECHECK)
        with self.assertRaises(agent_module.Upgraded):
            self.agent.step()

    def test_a_refusal_for_another_reason_ends_the_agent(self):
        """A refusal that is not of the version ends the agent, as without a
        tag.

        A wrong farm token, 401, pulls and tags nothing.
        """
        self.engine.introduce = unittest.mock.Mock(
            side_effect=engine_module.Refused(401, "the farm token is wrong")
        )
        with self.assertRaises(agent_module.AgentError):
            self.new_agent(follow=self.TAG).step()
        self.assertEqual(self.podman.tagged, [])

    def test_an_agent_that_follows_no_tag_ends(self):
        """An agent without a tag to follow ends with AgentError.

        It leaves its container, and pulls nothing.
        """
        agent = self.new_agent()
        self.engine.version = "9.9.9"
        with self.assertRaises(agent_module.AgentError):
            agent.step()
        self.assertEqual(self.podman.tagged, [])


class RestartTest(AgentTestCase):
    """An agent that restarts finds the containers of the one before it.

    So no exit status is lost, and each line of output reaches the engine
    once.
    """

    def run_with_output(self) -> tuple[int, int]:
        """Runs a task that printed two lines, both sent, then a third.

        Returns:
            The job and the invocation.
        """
        job = self.farm.submit(fixtures.job(frames=(1,))).id
        self.agent.step()
        self.container().output += ["line 1", "line 2"]
        self.agent.step()
        self.container().output.append("line 3")
        return job, self.container().invocation

    def assert_output(self, invocation: int, lines: int) -> None:
        """Checks that the engine holds lines 1 to a number, each once."""
        self.assertEqual(
            self.farm.output.read(invocation).decode().splitlines(),
            [f"line {number}" for number in range(1, lines + 1)],
        )

    def test_a_restart_goes_on_with_the_output_of_a_running_container(self):
        """The output of a container that still runs shows once.

        The new agent does not send again the two lines that the one before it
        sent, and it sends the ones after them.
        """
        job, invocation = self.run_with_output()
        restarted = self.new_agent()
        restarted.step()
        self.container().output.append("line 4")
        restarted.step()
        self.assert_output(invocation, 4)
        self.container().output.append("line 5")
        self.podman.exit(self.name(), 0)
        restarted.step()
        self.assert_output(invocation, 5)
        self.assertEqual(self.state(job, "1-1"), models.TaskState.COMPLETED)

    def test_a_restart_sends_the_rest_of_an_exited_container(self):
        """The output of a container that exited meanwhile shows once.

        The new agent sends the last line before it removes the container.
        """
        job, invocation = self.run_with_output()
        self.podman.exit(self.name(), 0)
        self.new_agent().step()
        self.assert_output(invocation, 3)
        self.assertEqual(self.state(job, "1-1"), models.TaskState.COMPLETED)
        self.assertEqual(self.podman.containers_by_name, {})

    def test_a_restart_whose_report_is_lost_sends_the_rest_once(self):
        """The rest of the output goes once, however often its report does."""
        job, invocation = self.run_with_output()
        self.podman.exit(self.name(), 0)
        restarted = self.new_agent()
        with unittest.mock.patch.object(
            self.engine, "report", side_effect=engine_module.Unreachable("lost")
        ):
            restarted.step()
            restarted.step()
        restarted.step()
        self.assert_output(invocation, 3)
        self.assertEqual(self.state(job, "1-1"), models.TaskState.COMPLETED)

    def test_a_restart_without_a_welcome_sends_the_rest(self):
        """An exited container keeps its output if the introduction is lost.

        The engine knows the host from the agent before, so it takes the
        report of an agent that it has not welcomed.
        """
        _, invocation = self.run_with_output()
        self.podman.exit(self.name(), 0)
        restarted = self.new_agent()
        with unittest.mock.patch.object(
            self.engine,
            "introduce",
            side_effect=engine_module.Unreachable("lost"),
        ):
            restarted.step()
        restarted.step()
        self.assert_output(invocation, 3)

    def test_a_lost_answer_does_not_repeat_the_output(self):
        """Lines whose acknowledgement is lost are not sent again.

        The engine holds them, and the agent asks before it goes on.
        """
        _, invocation = self.run_with_output()

        def beat_and_lose_the_answer(beat):
            self.farm.heartbeat(beat)
            raise engine_module.Unreachable("lost")

        with unittest.mock.patch.object(
            self.engine, "heartbeat", side_effect=beat_and_lose_the_answer
        ):
            self.agent.step()
        self.container().output.append("line 4")
        self.podman.exit(self.name(), 0)
        self.agent.step()
        self.assert_output(invocation, 4)

    def test_a_restart_reports_an_exited_container(self):
        """An agent that restarts reports a container that exited.

        A new agent finds the container by its labels, reports its 0 and removes
        it.
        """
        job = self.farm.submit(fixtures.job(frames=(1,))).id
        self.agent.step()
        self.podman.exit(self.name(), 0)
        self.new_agent().step()
        self.assertEqual(self.state(job, "1-1"), models.TaskState.COMPLETED)
        self.assertEqual(self.podman.containers_by_name, {})

    def test_a_container_that_never_started_is_the_hosts_fault(self):
        """A container that never started does not complete its task.

        The agent before this one died between the container's creation and
        its start. The new agent reports a fault of the host, and removes the
        container. The task is queued again with no retry counted, and the
        same step takes it.
        """
        job = self.farm.submit(fixtures.job(frames=(1,))).id
        self.agent.step()
        name = self.name()
        self.podman.exit(name, None)
        self.new_agent().step()
        self.assertNotIn(name, self.podman.containers_by_name)
        first, again = self.farm.invocations(job)
        self.assertEqual(first.state, models.InvocationState.FAULTED)
        self.assertIn("no exit status", first.fault)
        self.assertEqual(again.state, models.InvocationState.RUNNING)
        self.assertEqual(self.farm.task(job, "1-1").attempts, 0)

    def test_a_restart_adopts_a_running_container(self):
        """An agent that restarts adopts a container that still runs.

        The new agent starts no second container. Once the adopted one exits,
        the agent reports it and takes the next task.
        """
        job = self.farm.submit(fixtures.job(frames=(1, 2))).id
        self.agent.step()
        restarted = self.new_agent()
        restarted.step()
        self.assertEqual(len(self.podman.containers_by_name), 1)
        self.assertIsNotNone(restarted.current)
        self.podman.exit(self.name(), 0)
        restarted.step()
        self.assertEqual(self.state(job, "1-1"), models.TaskState.COMPLETED)
        self.assertEqual(self.state(job, "2-2"), models.TaskState.RUNNING)


class MountTest(AgentTestCase):
    """A host that lacks a farm mount takes no work, and says why."""

    def test_a_missing_mount_takes_no_work(self):
        """A host that lacks a farm mount takes no work, and says why.

        The agent's log and the host's reason both name the missing mount.
        """
        self.farm.submit(fixtures.job(frames=(1,)))
        self.mounts.discard("/mnt/shots")
        with self.assertLogs("penumbra.agent", "WARNING") as logged:
            self.agent.step()
        self.assertEqual(self.podman.containers_by_name, {})
        self.assertIn("/mnt/shots", "\n".join(logged.output))
        self.assertIn("/mnt/shots", self.farm.hosts()[0].reason)


class ShutdownTest(AgentTestCase):
    """On SIGTERM the agent suspends its invocation and says goodbye."""

    def test_shutdown_suspends_and_says_goodbye(self):
        """Shutdown suspends the invocation and says goodbye.

        The suspended task is queued again, and the host is offline at once.
        """
        job = self.farm.submit(fixtures.job(frames=(1,))).id
        self.agent.step()
        self.agent.shutdown()
        self.assertEqual(self.state(job, "1-1"), models.TaskState.QUEUED)
        self.assertFalse(self.farm.hosts()[0].online)


if __name__ == "__main__":
    unittest.main()
