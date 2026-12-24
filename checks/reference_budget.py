# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The size budget of the reference images.

A reference test renders a small scene, and compares the image with one kept
in the repository: its reference image, ``tests/references/*.exr``
(CONTRIBUTING.md, Testing policy). git keeps every version of a file for ever,
and every clone downloads them all. So the images have to be small: each is at
most MAX_FILE_BYTES, and all of them together at most MAX_TOTAL_BYTES.

For example, an image of 64×64 pixels, with four channels of 4 bytes each,
takes 64 × 64 × 4 × 4 = 65 536 bytes. That is 64 KiB, the most one image may
take. The .exr files are compressed, and take less.

This validator checks the size of each reference among the given files. When
there is one, it checks the total too, which counts every reference. With
--staged, as in the pre-commit hook, it counts the references of the index.
Otherwise it counts those of the working tree. ``checks.sources`` says what
the two are.

Usage: python3 -m checks.reference_budget [--staged] [--kind KIND]
                                          [--json FILE] [PATH...]
"""

from collections.abc import Iterable, Mapping, Sequence
import posixpath
import sys

from checks import git
from checks import report
from checks import sources

REFERENCES_DIR = "tests/references/"
REFERENCE_SUFFIX = ".exr"
MAX_FILE_BYTES = 64 * 1024
MAX_TOTAL_BYTES = 1024 * 1024
SUBJECT = "reference images over their budget"
# The rule that names this validator's failures.
RULE = "reference_budget"


def applies_to(path: str) -> bool:
    """Returns whether the file is a reference image."""
    return posixpath.dirname(path) + "/" == REFERENCES_DIR and path.endswith(
        REFERENCE_SUFFIX
    )


def errors_of(
    sizes: Mapping[str, int], checked: Iterable[str]
) -> list[report.Failure]:
    """Returns the failures of the reference images' sizes.

    Args:
        sizes: The size in bytes of every reference image, by path.
        checked: The references whose own size is checked. The total is
            checked when there is any.

    Returns:
        The failures; empty when the budget holds.
    """
    checked = [path for path in checked if applies_to(path)]
    failures = [
        report.Failure(
            RULE,
            f"{sizes[path]} bytes, over the {MAX_FILE_BYTES} bytes a"
            " reference may take",
            path,
        )
        for path in checked
        if sizes[path] > MAX_FILE_BYTES
    ]
    total = sum(sizes.values())
    if checked and total > MAX_TOTAL_BYTES:
        failures.append(
            report.Failure(
                RULE,
                f"the references take {total} bytes, over the"
                f" {MAX_TOTAL_BYTES} bytes they may take together",
                REFERENCES_DIR,
            )
        )
    return failures


def sizes_of(paths: Iterable[str], staged: bool) -> dict[str, int]:
    """Returns the size of every reference image and of the given ones.

    Args:
        paths: Files that may be untracked references.
        staged: Whether the sizes are those of the index rather than those
            of the working tree.

    Returns:
        The size in bytes of each reference, by path.
    """
    if staged:
        listed = git.run("ls-files", "-z", "--", REFERENCES_DIR).split("\0")
        return {
            path: int(git.run("cat-file", "-s", f":{path}"))
            for path in listed
            if applies_to(path)
        }
    present = {*sources.tracked(), *paths}
    return {
        path: (git.REPO_ROOT / path).stat().st_size
        for path in present
        if applies_to(path) and (git.REPO_ROOT / path).is_file()
    }


def validate(paths: Sequence[str], staged: bool) -> list[report.Failure]:
    """Validates the budget of the reference images among the files.

    Args:
        paths: The files, relative to the repository root.
        staged: Whether to read the index rather than the working tree.

    Returns:
        The failures; empty when no file is a reference or the budget
        holds.
    """
    if not any(applies_to(path) for path in paths):
        return []
    sizes = sizes_of(paths, staged)
    return errors_of(sizes, [path for path in paths if path in sizes])


def main(argv: Sequence[str] | None = None) -> int:
    """Validates the budget of the reference images among the given files.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when the budget holds, 1 otherwise.
    """
    args = sources.parse_file_arguments(argv)
    with report.json_records(args.json):
        staged = args.read is sources.read_staged
        return report.fail(SUBJECT, validate(args.paths, staged))


if __name__ == "__main__":
    sys.exit(main())
