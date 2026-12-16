# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Checks shared by the git hooks in .githooks/, forge and CI.

Validator modules (branch_name, commit_message, and the file validators spdx,
nolint, safety_comment, assume_nonnull, pragma_once, namespace, imath,
file_description, file_length, tense and reference_budget) expose a ``validate``
function and a ``main`` entry point, so each can be run as ``python3 -m
checks.<validator>``, with ``--json FILE`` to also write its failures as JSON
records. A file validator's ``validate`` returns its failures
(``report.Failure``: file, line, rule and message); branch_name's and
commit_message's, about no file, return their messages. Each validator's rule,
``RULE``, is its module's name. ``conventions`` runs every file validator but
file_description, which ``forge lint --only descriptions`` runs; ``claude_md``
has a ``main`` and no ``validate``. A validator's tests, where it has them, are
the unittest module beside it, ``<validator>_test.py``, which ``forge lint``
runs.

Report modules print a measure and never fail: ``readability``, the length
of the sentences of the comments and documents. ``comment_only`` checks that
a documentation change changes no code; ``forge lint --only comment-only``
runs it.

Driver modules run the tools: ``formatting`` (clang-format, pyink, isort),
``lint`` (clang-tidy, the clang-query rules of ``clang_query``, pylint,
actionlint and the Python ``embedded`` in workflows) and ``affected`` (the
translation units a change affects). ``edited_file`` formats and validates
the one file an agent just edited, for the Claude Code hook of
``.claude/settings.json``.

Helper modules have no entry point: ``git`` runs git and the tools from the
repository root, ``report`` prints failures uniformly and writes them as JSON
records, ``sources`` lists the repository's files and tells their kind, and
``prose`` reads the comments, docstrings and Markdown text of a file.

Only the Python 3 standard library is used.
"""
