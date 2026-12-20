# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The most words a sentence of a comment or a document may hold.

The Writing rules of CONTRIBUTING.md set it. ``checks.readability`` reports
the sentences over it, and forge's help names it. This module imports
nothing, so that forge's command line names the limit without the
readability report and what it imports.
"""

# A sentence over this many words breaks the rule (CONTRIBUTING.md, Writing).
LIMIT = 30
