# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The forge command line: see forge.cli.

Every step is echoed to stderr before it runs, and the command stops at the
first step that fails, with its exit status.

Usage: python3 -m forge COMMAND [OPTION...]
       python3 -m forge help [COMMAND]
"""

# Python fixes the name of a package's entry point, which is not a valid
# module name.
# pylint: disable=invalid-name

import sys

from forge import cli

if __name__ == "__main__":
    sys.exit(cli.main())
