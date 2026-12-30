# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of ``penumbra farm``: the engine, the totals of the hosts, and the
table of the hosts.

The hosts are those of a farm in the test's process, introduced as their
agents would introduce them.
"""

import json
import unittest

import penumbra
from penumbra import models
from penumbra.engine import schema
from tests.commands import render_test
from tests.engine import fixtures

# A database URL with a server and a password, which nothing may show.
SECRET_URL = "postgresql+psycopg://penumbra:hunter2@db.example/penumbra"


class FarmTest(render_test.CommandTestCase):
    """What ``penumbra farm`` prints of the farm."""

    def configure(self):
        return super().configure().model_copy(update={"database": SECRET_URL})

    def describe(
        self, host: str, devices: models.Devices | None = None
    ) -> None:
        """Introduces a host with its software and, if given, its devices."""
        self.farm.introduce(
            models.Introduction(
                host=host,
                version=penumbra.__version__,
                cpus=64,
                gpus=0 if devices is None else len(devices.gpus),
                memory=256 << 30,
                system=fixtures.SYSTEM,
                devices=devices,
            )
        )

    def lines(self, *options: str) -> list[str]:
        """Runs penumbra farm, checks that it succeeds, and returns its
        lines."""
        status, out, err = self.penumbra("farm", *options)
        self.assertEqual(status, 0, err)
        return out.splitlines()

    def test_the_engine_and_its_configuration(self):
        """The first lines name the engine, how long it has run, the umbra
        image, the mounts and the kind of the database."""
        self.clock.advance(3 * 86400 + 7200)
        lines = self.lines()
        self.assertEqual(
            lines[0],
            f"engine   http://testserver   penumbra {penumbra.__version__}"
            " (unknown), up 3 days",
        )
        self.assertEqual(lines[1], "umbra    ghcr.io/sergioffpc/umbra:latest")
        self.assertEqual(lines[2], f"mounts   {self.mount}")
        kind = {"sqlite": "SQLite", "postgresql": "PostgreSQL"}.get(
            self.database.dialect.name, "MariaDB"
        )
        self.assertEqual(lines[3], f"database {kind}")

    def test_the_totals_leave_out_the_offline_hosts(self):
        """The totals count the hosts by state, and add up the devices of
        those that are not offline, which they say. A host of unknown devices
        is named under them."""
        for host in ("gpu01", "gpu02", "gpu03", "gpu04"):
            self.describe(host, fixtures.devices())
        self.describe("cpu05")
        self.farm.disable("gpu03")
        self.farm.goodbye("gpu04")
        lines = self.lines()
        self.assertEqual(
            lines[4], "hosts    5: 3 enabled, 1 disabled, 1 offline"
        )
        self.assertEqual(
            lines[5],
            "devices  6 CPU nodes, 192 cores, 768 GiB, on the 4 hosts online",
        )
        self.assertEqual(
            lines[6], "         6 GPUs: 6 × NVIDIA RTX 6000 Ada (48 GiB)"
        )
        self.assertEqual(
            lines[7],
            "unknown  the devices of cpu05, whose agent has not sent them",
        )
        self.assertEqual(lines[8], "")
        self.assertEqual(lines[9].split()[0], "HOST")
        self.assertEqual(
            [line.split()[0] for line in lines[10:]],
            ["cpu05", "gpu01", "gpu02", "gpu03", "gpu04"],
        )

    def test_unusable_gpus_are_counted_apart(self):
        """The GPUs that umbra cannot use have a line of their own, with
        why."""
        devices = fixtures.devices(1)
        devices.gpus.append(
            models.Gpu(
                name=None,
                ordinal=1,
                product="NVIDIA GeForce RTX 4090",
                compute_capability="8.9",
                memory_bytes=24 << 30,
                numa_node=None,
                usable=False,
                reason="older than sm_120",
            )
        )
        self.describe("gpu01", devices)
        lines = self.lines()
        self.assertEqual(
            lines[6], "         1 GPU: NVIDIA RTX 6000 Ada (48 GiB)"
        )
        self.assertEqual(
            lines[7],
            "         1 GPU that umbra cannot use: NVIDIA GeForce RTX 4090"
            " (24 GiB), older than sm_120",
        )

    def test_a_host_of_another_version_is_marked(self):
        """A host whose penumbra differs from the engine's says its own in
        the table."""
        self.describe("gpu01", fixtures.devices())
        self.describe("gpu02", fixtures.devices())
        with self.database.begin() as connection:
            connection.execute(
                schema.hosts.update()
                .where(schema.hosts.c.name == "gpu02")
                .values(version="0.0.1")
            )
        rows = self.lines()[-2:]
        self.assertNotIn("penumbra", rows[0])
        self.assertTrue(
            rows[1].endswith(
                f"penumbra 0.0.1, not the engine's {penumbra.__version__}"
            ),
            rows[1],
        )

    def test_json_prints_the_engines_view(self):
        """--json prints the engine's view of the farm as one object, with
        the engine's URL."""
        self.describe("gpu01", fixtures.devices())
        view = json.loads("\n".join(self.lines("--json")))
        self.assertEqual(view["engine"], "http://testserver")
        self.assertIn(view["database"], ("sqlite", "postgresql", "mariadb"))
        self.assertEqual(view["host_counts"]["enabled"], 1)
        self.assertEqual(view["devices"]["cores"], 64)
        self.assertEqual(view["hosts"][0]["name"], "gpu01")

    def test_no_url_or_password_of_the_database_shows(self):
        """Neither the text nor the JSON holds the database's URL, server or
        password: the configured one, or the one the test runs on."""
        self.describe("gpu01", fixtures.devices())
        real = self.database.url.render_as_string(hide_password=False)
        secrets = ["hunter2", "db.example", SECRET_URL, real]
        for options in ((), ("--json",)):
            out = "\n".join(self.lines(*options))
            for secret in secrets:
                self.assertNotIn(secret, out, options)


if __name__ == "__main__":
    unittest.main()
