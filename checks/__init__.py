# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Checks shared by the git hooks in .githooks/, forge and CI.

Some rules of umbra can be read off the text of a file, or off a commit. For
example, every source file names its license, and every commit message has a
set shape. A person who reviews a change forgets such rules, and a program
does not. Each program here checks one of them, or runs a tool that does.

The same checks run in three places, so a developer hears of a mistake long
before CI does:

- git runs the hooks of .githooks/ at each commit and at each push;
- a developer runs ``python3 -m forge lint`` (forge/commands.py);
- CI runs forge on each pull request.

A module of this package is a validator, a guard, a driver or a helper.

Validators. A validator checks one rule, and changes no file:

- branch_name and commit_message check what git names and records;
- the file validators check files: spdx, nolint, safety_comment,
  assume_nonnull, pragma_once, namespace, imath, file_description,
  file_length, tense and reference_budget;
- claude_md checks CLAUDE.md against the documents it copies.

``python3 -m checks.<validator>`` runs one, and ``--json FILE`` also writes
its failures for a program to read. The rule of a failure is the name of the
validator's module, which the module holds as ``RULE``. Every validator has a
``main``, and all but claude_md a ``validate`` function too. A file
validator's ``validate`` returns failures (``report.Failure``). That of
branch_name and of commit_message returns messages, since their failures are
about no file. The validators have no tests: use over the repository
validates them, as the rest of the infrastructure.

``conventions`` runs every file validator but file_description, which
``forge lint --only descriptions`` runs.

The guard. ``comment_only`` checks that a change of documentation changes no
code. ``forge lint --only comment-only`` runs it.

Drivers. A driver runs tools that others wrote, and reports what they find:

- ``formatting``: clang-format, pyink and isort, which lay out the code;
- ``lint``: clang-tidy, with umbra's own rules (``umbra_rules``), pylint and
  actionlint, which look for mistakes in the code. It also checks the Python
  that ``embedded`` finds in the workflows;
- ``affected``: the C++ files that a change can affect, so that a lint reads
  only those;
- ``edited_file`` formats and validates the one file an agent just edited.
  The Claude Code hook of ``.claude/settings.json`` runs it.

Helpers. The other modules serve those above:

- ``git`` runs git and the tools from the repository root;
- ``report`` prints failures in one way, and writes them as JSON records;
- ``sources`` lists the repository's files and tells their kind;
- ``prose`` reads the comments, docstrings and Markdown text of a file;
- ``clang_tidy_cache`` and ``tool_cache`` keep the results of clang-tidy,
  so that a file that did not change is not analyzed again;
- ``umbra_rules`` says which warnings of umbra's own rules fail the lint.

Only the Python 3 standard library is used.
"""
