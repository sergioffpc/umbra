# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of checks.lint."""

import os
import pathlib
import re
import tempfile
import unittest
from unittest import mock

from checks import git
from checks import lint


class ClangTidyCacheTest(unittest.TestCase):
    """clang-tidy's cache is keyed by paths relative to the tree's root."""

    def prepare(self) -> lint.ClangTidyCache:
        """Prepares the cache with a stand-in for ctcache and clang-tidy."""
        directory = pathlib.Path(
            self.enterContext(tempfile.TemporaryDirectory())
        )
        client = directory / "clang_tidy_cache.py"
        client.touch()
        binary = directory / "clang-tidy"
        binary.write_bytes(b"clang-tidy")
        self.enterContext(mock.patch.object(lint, "CTCACHE_CLIENT", client))
        self.enterContext(
            mock.patch.object(lint.shutil, "which", return_value=str(binary))
        )
        self.enterContext(
            mock.patch.dict(os.environ, {"XDG_CACHE_HOME": str(directory)})
        )
        return lint.prepare_clang_tidy_cache()

    def test_strips_the_trees_root_from_what_ctcache_hashes(self):
        """A worktree hits what another tree cached: ctcache strips the
        root of the tree from the arguments and the preprocessed source.
        """
        strip = self.prepare().environment["CTCACHE_STRIP"]
        path = f"{git.PACKAGE_ROOT}/src/core/log.cc"
        self.assertEqual(re.sub(strip, "", path), "src/core/log.cc")


if __name__ == "__main__":
    unittest.main()
