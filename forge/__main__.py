# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The forge command line: see forge.cli.

forge echoes every step to stderr before the step runs. The command stops
at the first step that fails, with that step's exit status.

Usage: python3 -m forge COMMAND [OPTION...]
       python3 -m forge help [COMMAND]
"""

# Python fixes the name of a package's entry point, and that name is not a
# valid module name.
# pylint: disable=invalid-name

import sys

from forge import cli

if __name__ == "__main__":
    sys.exit(cli.main())
