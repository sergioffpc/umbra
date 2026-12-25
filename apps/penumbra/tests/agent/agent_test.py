# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the agent: what it does with its host's containers, and when.

Everything around the agent is in the test's process, and nothing waits. The
containers are those of a fake podman, which run until the test ends them. The
engine is a farm of the test, and the test may cut the agent off from it. The
clock moves only when the test moves it.
"""

import unittest

from penumbra import models
from penumbra.agent import agent as agent_module
from penumbra.agent import engine as engine_module
from penumbra.agent import podman as podman_module
from penumbra.engine import farm as farm_module
from tests.engine import fixtures


class FakeContainer:
    """A container of the fake podman."""

    def __init__(self, invocation, image, arguments, mounts):
        self.invocation = invocation
        self.image = image
        self.arguments = arguments
        self.mounts = mounts
        self.running = True
        self.exit_status = None
        self.output: list[str] = []


class FakePodman:
    """podman, as the agent sees it.

    Its containers run until the test ends them.
    """

    def __init__(self):
        self.containers_by_name: dict[str, FakeContainer] = {}
        self.images_present: set[str] = set()
        self.pull_error: str | None = None
        self.run_error: str | None = None
        # The exit status of a container on SIGTERM, where umbra suspends.
        self.on_stop = 75
        self.stops: list[str] = []

    def pull(self, image):
        if self.pull_error:
            raise podman_module.PodmanError(self.pull_error)
        self.images_present.add(image)

    def run(self, invocation, job, task, image, arguments, mounts, gpus):
        del job, task, gpus  # Unused by the fake.
        if self.run_error:
            raise podman_module.PodmanError(self.run_error)
        self.containers_by_name[podman_module.container_name(invocation)] = (
            FakeContainer(invocation, image, list(arguments), list(mounts))
        )

    def containers(self):
        return [
            podman_module.Container(
                name, c.invocation, c.running, c.exit_status
            )
            for name, c in self.containers_by_name.items()
        ]

    def logs(self, name):
        return list(self.containers_by_name[name].output)

    def stop(self, name, grace):
        del grace  # Unused by the fake.
        self.stops.append(name)
        # umbra prints that it suspended as it exits.
        self.containers_by_name[name].output.append("Suspended")
        self.exit(name, self.on_stop)

    def remove(self, name):
        self.containers_by_name.pop(name, None)

    def images(self):
        return sorted(self.images_present)

    def remove_image(self, image):
        self.images_present.discard(image)

    def exit(self, name, status):
        """Ends a container with an exit status.

        A status of None stands for a container that never started.
        """
        container = self.containers_by_name[name]
        container.running = False
        container.exit_status = status


class FakeEngine:
    """The calls of the agents' API, made on a farm, unless cut off."""

    def __init__(self, farm):
        self.farm = farm
        self.reachable = True

    def _reach(self, call, *arguments):
        if not self.reachable:
            raise engine_module.Unreachable("cut off")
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


class AgentTestCase(fixtures.FarmTestCase):
    """A test with an agent of host h1, over a fake podman and engine."""

    def setUp(self):
        super().setUp()
        self.podman = FakePodman()
        self.engine = FakeEngine(self.farm)
        self.mounts = set(self.configuration.mounts)
        self.agent = self.new_agent()

    def new_agent(self) -> agent_module.Agent:
        """Returns a new agent of h1, as one that starts."""
        return agent_module.Agent(
            self.engine,
            self.podman,
            agent_module.Host(name="h1", cpus=8, gpus=1, memory=1 << 30),
            self.clock,
            exists=lambda mount: mount in self.mounts,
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


class RestartTest(AgentTestCase):
    """An agent that restarts finds the containers of the one before it.

    So no exit status is lost.
    """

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
