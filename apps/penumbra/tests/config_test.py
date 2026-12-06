# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the engine's configuration and of the farm token."""

import os
import pathlib
import tempfile
import unittest
from unittest import mock

from penumbra import config
from penumbra import token


class ConfigTest(unittest.TestCase):
    """The engine's TOML configuration."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = pathlib.Path(directory.name) / "engine.toml"

    def load(self, text: str) -> config.EngineConfig:
        """Reads a configuration of the given text."""
        self.path.write_text(text, encoding="utf-8")
        return config.load(self.path)

    def test_an_empty_file_is_the_defaults(self):
        engine = self.load("")
        self.assertEqual(engine.retries, 2)
        self.assertEqual(
            engine.database_url(), "sqlite:////var/lib/penumbra/penumbra.db"
        )
        self.assertEqual(engine.address(), ("0.0.0.0", 8740))

    def test_a_loss_not_longer_than_fencing_heartbeat_and_grace_is_refused(
        self,
    ):
        with self.assertRaises(config.ConfigError) as refused:
            self.load("fence = 60\nheartbeat = 10\ngrace = 300\nloss = 370\n")
        self.assertIn("loss", str(refused.exception))
        self.load("fence = 60\nheartbeat = 10\ngrace = 300\nloss = 371\n")

    def test_an_unknown_key_is_refused_by_name(self):
        with self.assertRaises(config.ConfigError) as refused:
            self.load("retires = 3\n")
        self.assertIn("retires", str(refused.exception))

    def test_a_relative_mount_is_refused(self):
        with self.assertRaises(config.ConfigError):
            self.load('mounts = ["renders"]\n')


class TokenTest(unittest.TestCase):
    """The farm token, from the environment or a file of its owner's."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.file = pathlib.Path(directory.name) / "token"
        self.file.write_text("from-file\n", encoding="utf-8")
        self.file.chmod(0o600)

    def test_the_environment_wins_over_the_default_file(self):
        with mock.patch.dict(os.environ, {"PENUMBRA_TOKEN": "from-env"}):
            self.assertEqual(token.load(), "from-env")

    def test_a_file_only_its_owner_reads_is_read(self):
        self.assertEqual(token.load(self.file), "from-file")

    def test_a_file_others_can_read_is_refused(self):
        self.file.chmod(0o644)
        with self.assertRaises(token.TokenError) as refused:
            token.load(self.file)
        self.assertIn("chmod 600", str(refused.exception))


if __name__ == "__main__":
    unittest.main()
