# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``python3 -m penumbra`` runs the penumbra command, as its script does."""

# Python fixes the name of a package's entry point. That name is not a
# valid module name.
# pylint: disable=invalid-name

import sys

from penumbra import cli

if __name__ == "__main__":
    sys.exit(cli.main())
