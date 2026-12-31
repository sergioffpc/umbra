# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the engine's configuration, and of the farm token's sources."""

import os
import pathlib
import tempfile
import unittest
from unittest import mock

from penumbra import config
from penumbra import token


class ConfigTest(unittest.TestCase):
    """The engine's TOML file: its defaults, and what it refuses."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = pathlib.Path(directory.name) / "engine.toml"

    def load(self, text: str) -> config.EngineConfig:
        """Reads a configuration of the given text."""
        self.path.write_text(text, encoding="utf-8")
        return config.load(self.path)

    def test_an_empty_file_is_the_defaults(self):
        """An empty file configures the defaults.

        The retries, the SQLite file in the data directory and the address are
        the defaults.
        """
        engine = self.load("")
        self.assertEqual(engine.retries, 2)
        self.assertEqual(
            engine.database_url(), "sqlite:////var/lib/penumbra/penumbra.db"
        )
        self.assertEqual(engine.address(), ("0.0.0.0", 8740))

    def test_a_loss_not_longer_than_fencing_heartbeat_and_grace_is_refused(
        self,
    ):
        """A loss L that is not longer than F, H and grace together is refused.

        F is 60, H is 10 and the grace period is 300, which makes 370. An L of
        370 is refused, and one of 371 is accepted.
        """
        with self.assertRaises(config.ConfigError) as refused:
            self.load("fence = 60\nheartbeat = 10\ngrace = 300\nloss = 370\n")
        self.assertIn("loss", str(refused.exception))
        self.load("fence = 60\nheartbeat = 10\ngrace = 300\nloss = 371\n")

    def test_an_unknown_key_is_refused_by_name(self):
        """An unknown key is refused, and the error names it.

        So a misspelt key, here ``retires`` for ``retries``, is not ignored.
        """
        with self.assertRaises(config.ConfigError) as refused:
            self.load("retires = 3\n")
        self.assertIn("retires", str(refused.exception))

    def test_a_relative_mount_is_refused(self):
        """A mount that is not an absolute path is refused."""
        with self.assertRaises(config.ConfigError):
            self.load('mounts = ["renders"]\n')


class TokenTest(unittest.TestCase):
    """The farm token, from the environment or from a file."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.file = pathlib.Path(directory.name) / "token"
        self.file.write_text("from-file\n", encoding="utf-8")
        self.file.chmod(0o600)

    def test_the_environment_wins_over_the_default_file(self):
        """PENUMBRA_TOKEN wins over the default token file."""
        with mock.patch.dict(os.environ, {"PENUMBRA_TOKEN": "from-env"}):
            self.assertEqual(token.load(), "from-env")

    def test_a_file_only_its_owner_reads_is_read(self):
        """A token file that only its owner can read gives its first line.

        The file has mode 600.
        """
        self.assertEqual(token.load(self.file), "from-file")

    def test_a_file_others_can_read_is_refused(self):
        """A token file that others can read is refused.

        A file of mode 644, which anyone may read, is refused. The error says
        to run chmod 600.
        """
        self.file.chmod(0o644)
        with self.assertRaises(token.TokenError) as refused:
            token.load(self.file)
        self.assertIn("chmod 600", str(refused.exception))


if __name__ == "__main__":
    unittest.main()
