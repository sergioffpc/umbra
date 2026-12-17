# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Checks shared by the git hooks in .githooks/, forge and CI.

Validator modules check one rule each:

- branch_name and commit_message;
- the file validators spdx, nolint, safety_comment, assume_nonnull,
  pragma_once, namespace, imath, file_description, file_length, tense and
  reference_budget.

Each validator exposes a ``validate`` function and a ``main`` entry point.
``python3 -m checks.<validator>`` runs one. ``--json FILE`` also writes its
failures as JSON records. A file validator's ``validate`` returns its
failures (``report.Failure``: file, line, rule and message). The
``validate`` of branch_name and of commit_message returns messages, since
their failures are about no file. Each validator's rule, ``RULE``, is its
module's name. ``conventions`` runs every file validator but
file_description. ``forge lint --only descriptions`` runs file_description.
``claude_md`` has a ``main`` and no ``validate``. A validator's tests, where
they exist, are the unittest module beside it, ``<validator>_test.py``.
``forge lint`` runs them.

Report modules print a measure and never fail: ``readability`` measures the
length of the sentences of the comments and documents. ``comment_only``
checks that a documentation change changes no code. ``forge lint --only
comment-only`` runs it.

Driver modules run the tools:

- ``formatting``: clang-format, pyink and isort;
- ``lint``: clang-tidy, the clang-query rules of ``clang_query``, pylint,
  actionlint and the Python ``embedded`` in workflows;
- ``affected``: the translation units a change affects.

``edited_file`` formats and validates the one file an agent just edited. The
Claude Code hook of ``.claude/settings.json`` runs it.

Helper modules have no entry point:

- ``git`` runs git and the tools from the repository root;
- ``report`` prints failures uniformly and writes them as JSON records;
- ``sources`` lists the repository's files and tells their kind;
- ``prose`` reads the comments, docstrings and Markdown text of a file.

Only the Python 3 standard library is used.
"""
