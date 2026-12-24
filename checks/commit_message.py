# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Conventional Commits 1.0.0 plus the project's commit message rules.

Conventional Commits is a public convention for the first line of a commit
message, the header (https://www.conventionalcommits.org/en/v1.0.0/). The
header says what kind of change the commit makes, and to what part. A person
or a program that reads the history can then pick out the changes of one kind.
For example:

  feat(checkpoint): record the build that wrote it
  │    │            └─ the description
  │    └─ the scope: the part of umbra that changes
  └─ the type: a new feature

The whole message has this shape, where the parts in brackets are optional:

    <type>[(<scope>)][!]: <description>

    [body]

    [footers]

- type: one of TYPES;
- scope: a group of modules or a module, by the name of its directory under
  src/ (render, backend, sampler), or one of FIXED_SCOPES. Among those are
  penumbra, the application of apps/penumbra, and release, the release's
  images and assets;
- ``!``: the change breaks what users rely on;
- description: English (ASCII), imperative ("add", not "added"), starting
  with a lowercase letter, no trailing period;
- header: at most MAX_HEADER_LENGTH characters;
- body: separated from the header by a blank line;
- sign-off: a ``Signed-off-by: Name <email>`` line, whose email is the
  author's. With it the author states that they have the right to submit the
  change (the Developer Certificate of Origin, in CONTRIBUTING.md). It is
  checked when the author is known.

This module checks a message read from FILE without a sign-off, as for a pull
request title. With --sign-off, the message must carry the sign-off of the
author git would record (``git var GIT_AUTHOR_IDENT``).

With --since BASE, this module validates the commits of BASE..HEAD instead,
those of HEAD that BASE does not hold, sign-off included. ``forge lint`` runs
it so, since develop. It skips merge commits. It validates nothing when BASE
does not exist, as in a shallow clone, which holds only the newest commits.

The commit-msg hook (.githooks/commit-msg) and CI's check of a pull request
(forge/pull_request.py) call ``validate`` themselves.

--json FILE also writes the failures as JSON records (see ``checks.report``).

Usage: python3 -m checks.commit_message [--allow-autosquash] [--sign-off] FILE
       (FILE is ``-`` to read the message from stdin)
       python3 -m checks.commit_message [--allow-autosquash] --since BASE
       (either one takes --json FILE)
"""

import argparse
from collections.abc import Sequence
import pathlib
import re
import subprocess
import sys

from checks import git
from checks import namespace
from checks import report

# The rule that names this validator's failures.
RULE = "commit_message"
TYPES = (
    "feat",
    "fix",
    "perf",
    "refactor",
    "docs",
    "test",
    "build",
    "ci",
    "style",
    "chore",
    "revert",
)
FIXED_SCOPES = ("deps", "ci", "devcontainer", "lint", "penumbra", "release")
MAX_HEADER_LENGTH = 72
# The header of a commit that corrects an earlier one of the same branch opens
# with one of these. ``git rebase --autosquash`` joins the two into one commit.
AUTOSQUASH_PREFIXES = ("fixup! ", "squash! ", "amend! ")
# The line below which git puts the diff in a message file, for the author to
# read. git keeps nothing from this line on.
SCISSORS = "------------------------ >8 ------------------------"

HEADER = re.compile(
    r"^(?P<type>[a-z]+)"
    r"(?:\((?P<scope>[^()]*)\))?"
    r"(?P<breaking>!)?"
    r": (?P<description>\S.*)$"
)
SIGN_OFF = re.compile(r"^Signed-off-by: (?P<name>\S.*?) <(?P<email>[^<>\s]+)>$")
IDENT = re.compile(r"^(?P<name>.*?) <(?P<email>[^<>]*)>")

# Words that end like non-imperative verb forms but are imperative themselves.
IMPERATIVE_EXCEPTIONS = frozenset(
    {
        "bring",
        "embed",
        "ping",
        "ring",
        "shed",
        "sing",
        "spring",
        "string",
        "swing",
        "wing",
    }
)
# Endings of words that end in "s" without being a third-person form.
NON_THIRD_PERSON_S_ENDINGS = ("ss", "us", "is", "as", "os")


def module_scopes(root: pathlib.Path = git.REPO_ROOT) -> frozenset[str]:
    """Returns the module scopes.

    Args:
        root: The repository root.

    Returns:
        The names of the directories of ``src/`` that are a group of
        modules, lead to one, or are a module. The bridges are one scope,
        ``bridge``: a dependency's bridge is none.
    """
    src = root / "src"
    if not src.is_dir():
        return frozenset()
    scopes = {entry.name for entry in src.iterdir() if entry.is_dir()}
    for group in namespace.GROUPS:
        directory = src.joinpath(*group)
        if group[-1] == "bridge" or not directory.is_dir():
            continue
        scopes.update(group)
        scopes.update(
            entry.name for entry in directory.iterdir() if entry.is_dir()
        )
    return frozenset(scopes)


def allowed_scopes(root: pathlib.Path = git.REPO_ROOT) -> frozenset[str]:
    """Returns every scope a commit may use.

    Args:
        root: The repository root.

    Returns:
        FIXED_SCOPES plus the module scopes.
    """
    return frozenset(FIXED_SCOPES) | module_scopes(root)


def clean(raw: str, comment_char: str = "#") -> str:
    """Strips what git strips from a message file before committing.

    git writes hints for the author into the message file, as comments. They
    are no part of the message. The function drops everything from the
    scissors line on, comment lines, trailing whitespace, and leading and
    trailing blank lines.

    Args:
        raw: The contents of the message file.
        comment_char: The comment prefix (git's ``core.commentChar``).

    Returns:
        The message without them.
    """
    lines = []
    for line in raw.splitlines():
        if line.startswith(comment_char) and SCISSORS in line:
            break
        if line.startswith(comment_char):
            continue
        lines.append(line.rstrip())
    return "\n".join(lines).strip("\n")


def is_autosquash(message: str) -> bool:
    """Returns whether the message is a fixup!, squash! or amend! commit."""
    return message.startswith(AUTOSQUASH_PREFIXES)


def _is_imperative(word: str) -> bool:
    """Returns whether a word looks like an imperative verb.

    The function judges by the ending. It rejects a word in ``-ed`` (added),
    ``-ing`` (adding) or ``-s`` (adds). It accepts IMPERATIVE_EXCEPTIONS, the
    words in ``-eed`` (feed), and those with one of
    NON_THIRD_PERSON_S_ENDINGS (pass).
    """
    word = word.lower()
    if word in IMPERATIVE_EXCEPTIONS or word.endswith("eed"):
        return True
    if word.endswith(("ed", "ing")):
        return False
    return not (
        word.endswith("s") and not word.endswith(NON_THIRD_PERSON_S_ENDINGS)
    )


def _validate_description(description: str) -> list[str]:
    """Returns the errors in the description part of a header."""
    errors = []
    if description[0].isupper():
        errors.append(
            f"description must start in lowercase: {description[0]!r}"
        )
    if description.endswith("."):
        errors.append("description must not end with a period")
    first_word = re.match(r"[A-Za-z]*", description).group()
    if first_word and not _is_imperative(first_word):
        errors.append(
            "description must use the imperative mood "
            f"(for example 'add', not 'added' or 'adds'): {first_word!r}"
        )
    return errors


def validate_header(header: str, scopes: frozenset[str]) -> list[str]:
    """Validates a commit header, or a pull request title.

    Args:
        header: The first line of the commit message.
        scopes: The scopes the header may use.

    Returns:
        The human-readable errors; empty when the header is valid.
    """
    errors = []
    if len(header) > MAX_HEADER_LENGTH:
        errors.append(
            f"header is {len(header)} characters long; "
            f"the maximum is {MAX_HEADER_LENGTH}"
        )
    if not header.isascii():
        errors.append(
            "header must be written in English, using ASCII characters only"
        )
    match = HEADER.match(header)
    if match is None:
        errors.append(
            "header must look like '<type>[(<scope>)][!]: <description>': "
            f"{header!r}"
        )
        return errors
    commit_type = match["type"]
    if commit_type not in TYPES:
        types = ", ".join(TYPES)
        errors.append(f"unknown type {commit_type!r}; use one of: {types}")
    scope = match["scope"]
    if scope is not None and scope not in scopes:
        names = ", ".join(sorted(scopes))
        errors.append(
            f"unknown scope {scope!r}; use a module name or one of: {names}"
        )
    errors.extend(_validate_description(match["description"]))
    return errors


def validate_sign_off(message: str, author: str) -> list[str]:
    """Validates the Developer Certificate of Origin sign-off of a message.

    Args:
        message: The cleaned commit message.
        author: The email of the commit author.

    Returns:
        The human-readable errors; empty when a ``Signed-off-by`` trailer
        carries the author's email (compared case-insensitively).
    """
    emails = [
        match["email"]
        for match in map(SIGN_OFF.match, message.split("\n")[1:])
        if match is not None
    ]
    if author.lower() in (email.lower() for email in emails):
        return []
    if not emails:
        return [
            "missing 'Signed-off-by: Name <email>' trailer: commit with "
            "'git commit -s' (see Developer Certificate of Origin in "
            "CONTRIBUTING.md)"
        ]
    found = ", ".join(emails)
    return [
        f"no Signed-off-by trailer for the author <{author}> "
        f"(found: {found}); commit with 'git commit -s' as the author"
    ]


def author_email() -> str:
    """Returns the email of the author git would record for a new commit.

    Honors ``GIT_AUTHOR_EMAIL``, which ``git commit`` sets for its hooks,
    including when ``--amend`` keeps the original author.
    """
    ident = git.run("var", "GIT_AUTHOR_IDENT").strip()
    match = IDENT.match(ident)
    return match["email"] if match is not None else ""


def validate(
    message: str,
    scopes: frozenset[str],
    *,
    allow_autosquash: bool = False,
    author: str | None = None,
) -> list[str]:
    """Validates a cleaned commit message.

    Args:
        message: The message, as returned by ``clean``.
        scopes: The scopes the header may use.
        allow_autosquash: Whether to accept fixup!, squash! and amend!
            commits (local work before ``git rebase --autosquash``).
        author: The email of the commit author, whose sign-off the message
            must carry; None to skip the sign-off, as for a pull request
            title.

    Returns:
        The human-readable errors; empty when the message is valid.
    """
    if not message.strip():
        return ["commit message is empty"]
    if is_autosquash(message):
        if allow_autosquash:
            return []
        return [
            "fixup!, squash! and amend! commits must be squashed before "
            "merging"
        ]
    header, *rest = message.split("\n")
    errors = validate_header(header, scopes)
    if rest and rest[0].strip():
        errors.append("the header must be followed by a blank line")
    if author is not None:
        errors.extend(validate_sign_off(message, author))
    return errors


def validate_history(
    base: str, scopes: frozenset[str], *, allow_autosquash: bool = False
) -> list[str]:
    """Validates the messages of the commits of BASE..HEAD.

    Args:
        base: The revision the commits are based on, for example
            ``develop``.
        scopes: The scopes a header may use.
        allow_autosquash: Whether to accept fixup!, squash! and amend!
            commits.

    Returns:
        The human-readable errors, each prefixed with the commit; empty when
        every message is valid or when ``base`` does not exist.
    """
    try:
        git.run("rev-parse", "--verify", "--quiet", f"{base}^{{commit}}")
    except subprocess.CalledProcessError:
        print(f"{base} does not exist: no commits to validate", file=sys.stderr)
        return []
    shas = git.run("rev-list", "--no-merges", f"{base}..HEAD").split()
    errors = []
    for sha in shas:
        message = git.run("log", "-1", "--format=%B", sha).strip()
        author = git.run("log", "-1", "--format=%ae", sha).strip()
        header = message.split("\n", 1)[0]
        errors.extend(
            f"{sha[:12]} {header!r}: {error}"
            for error in validate(
                message,
                scopes,
                allow_autosquash=allow_autosquash,
                author=author,
            )
        )
    return errors


def main(argv: Sequence[str] | None = None) -> int:
    """Validates the commit message in the file given on the command line.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when the message is valid, 1 otherwise.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("file", nargs="?", help="message file, or - for stdin")
    source.add_argument(
        "--since",
        metavar="BASE",
        help="validate the commits of BASE..HEAD instead",
    )
    parser.add_argument(
        "--allow-autosquash",
        action="store_true",
        help="accept fixup!, squash! and amend! commits",
    )
    parser.add_argument(
        "--sign-off",
        action="store_true",
        help="require the sign-off of the author of the next commit (FILE)",
    )
    report.add_json_argument(parser)
    args = parser.parse_args(argv)
    with report.json_records(args.json):
        return run(args)


def run(args: argparse.Namespace) -> int:
    """Validates the message or the commits that the command line names.

    Args:
        args: The parsed command line.

    Returns:
        The process exit status: 0 when every message is valid, 1 otherwise.
    """
    if args.since is not None:
        errors = validate_history(
            args.since,
            allowed_scopes(),
            allow_autosquash=args.allow_autosquash,
        )
        return report.fail(
            "invalid commit messages", report.messages(RULE, errors)
        )
    if args.file == "-":
        raw = sys.stdin.read()
    else:
        raw = pathlib.Path(args.file).read_text(encoding="utf-8")
    message = clean(raw)
    errors = validate(
        message,
        allowed_scopes(),
        allow_autosquash=args.allow_autosquash,
        author=author_email() if args.sign_off else None,
    )
    return report.fail("invalid commit message", report.messages(RULE, errors))


if __name__ == "__main__":
    sys.exit(main())
