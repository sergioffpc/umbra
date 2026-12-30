# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of ``penumbra host``: the table of the hosts, and the detail of one.

The hosts are those of a farm in the test's process, introduced as their
agents would introduce them.
"""

import json
import time
import unittest

import penumbra
from penumbra import models
from tests.commands import render_test
from tests.engine import fixtures


class HostTest(render_test.CommandTestCase):
    """What ``penumbra host`` prints of the hosts."""

    def introduce_described(self, host: str = "gpu01") -> None:
        """Introduces a host with its software and devices: two CPU nodes,
        two usable GPUs and one too old."""
        devices = fixtures.devices()
        devices.gpus.append(
            models.Gpu(
                name=None,
                ordinal=2,
                product="NVIDIA GeForce RTX 4090",
                compute_capability="8.9",
                memory_bytes=24 << 30,
                numa_node=None,
                usable=False,
                reason="older than sm_120",
            )
        )
        self.farm.introduce(
            models.Introduction(
                host=host,
                version=penumbra.__version__,
                cpus=128,
                gpus=2,
                memory=256 << 30,
                system=fixtures.SYSTEM,
                devices=devices,
            )
        )

    def test_the_table_names_the_models(self):
        """The table keeps its columns, and its CPUS and GPUS name the models,
        grouped. The GPUs are those that umbra can use."""
        self.introduce_described()
        status, out, _ = self.penumbra("host")
        self.assertEqual(status, 0)
        header, row = out.splitlines()
        self.assertEqual(
            header.split(),
            ["HOST", "STATE", "TASK", "CPUS", "GPUS", "MEMORY", "WHY"],
        )
        self.assertIn("2 × AMD EPYC 9354 (64 cores)  2 × RTX 6000 Ada", row)
        self.assertIn("256 GiB", row)

    def test_a_host_not_yet_described_shows_unknown(self):
        """A host whose agent has sent no devices shows them as unknown, in
        the table and in the detail, and never as zero."""
        self.introduce("h1", gpus=0)
        _, out, _ = self.penumbra("host")
        self.assertIn("unknown  unknown", out.splitlines()[1])
        _, out, _ = self.penumbra("host", "h1")
        self.assertIn("system unknown", out)
        self.assertIn("devices  unknown", out)

    def test_the_detail_of_a_host(self):
        """``penumbra host <name>`` shows the host's state, software, mounts
        and devices. The second CPU node, whose caches are those of the first,
        leaves them out."""
        self.introduce_described()
        status, out, _ = self.penumbra("host", "gpu01")
        self.assertEqual(status, 0)
        started = time.strftime(
            "%Y-%m-%d %H:%M:%S", time.localtime(fixtures.SYSTEM.started)
        )
        self.assertEqual(
            out,
            f"gpu01    enabled, idle   penumbra {penumbra.__version__}   podman"
            " 5.4.2   ubuntu 26.04   kernel 6.17.0-8-generic\n"
            f"started  {started}\n"
            f"mounts   {self.mount}\n"
            "cpu0     AMD EPYC 9354, NUMA node 0, 32 cores, 64 threads,"
            " 128 GiB\n"
            "         L1d 32 KiB per core, L2 1 MiB per core, L3 32 MiB per 8"
            " cores\n"
            "cpu1     AMD EPYC 9354, NUMA node 1, 32 cores, 64 threads,"
            " 128 GiB\n"
            "gpu0     NVIDIA RTX 6000 Ada, 48 GiB, compute 8.9, NUMA node 0\n"
            "gpu1     NVIDIA RTX 6000 Ada, 48 GiB, compute 8.9, NUMA node 1\n"
            "driver   580.82\n"
            "unusable NVIDIA GeForce RTX 4090 (CUDA ordinal 2): older than"
            " sm_120\n",
        )

    def test_the_detail_gives_the_task_and_why(self):
        """The detail gives the task that the host runs, and why it takes no
        work."""
        self.introduce_described()
        self.assertEqual(self.render()[0], 0)
        self.take("gpu01")
        self.penumbra("host", "disable", "gpu01")
        _, out, _ = self.penumbra("host", "gpu01")
        self.assertIn("disabled, running 1/1-1", out)
        self.assertIn("why      disabled", out)

    def test_json_prints_the_engines_view(self):
        """--json prints the engine's view, of every host or of one."""
        self.introduce_described()
        self.introduce("h1")
        _, out, _ = self.penumbra("host", "--json")
        hosts = json.loads(out)
        self.assertEqual([one["name"] for one in hosts], ["gpu01", "h1"])
        self.assertEqual(
            hosts[0]["devices"]["cpus"][0]["model"], "AMD EPYC 9354"
        )
        _, out, _ = self.penumbra("host", "h1", "--json")
        self.assertEqual(json.loads(out), hosts[1])

    def test_a_name_of_no_host_is_a_usage_error(self):
        """A name of no host is a usage error, which lists the hosts."""
        self.introduce_described()
        self.introduce("h1")
        status, _, err = self.penumbra("host", "gpu02")
        self.assertEqual(status, 2)
        self.assertIn("no host gpu02; the hosts are: gpu01, h1", err)

    def test_an_action_needs_a_host_and_a_host_no_second_name(self):
        """disable and enable need a host, and a host takes no second name."""
        status, _, err = self.penumbra("host", "disable")
        self.assertEqual(status, 2)
        self.assertIn("needs a host's name", err)
        status, _, err = self.penumbra("host", "gpu01", "h1")
        self.assertEqual(status, 2)
        self.assertIn("disable or enable", err)


if __name__ == "__main__":
    unittest.main()
