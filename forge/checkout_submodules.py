# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Checks out the submodules that a layer image is built from.

A submodule is another repository at a place inside this one, at a given
commit. umbra has its dependencies so. All of them together are large, and a
layer image (forge/layer_image.py) needs only some. So the command checks out
only the submodules among the layer's inputs, and of each the one commit, not
its history (depth 1).

It adds the nested submodules that a build needs, submodules of a submodule
(``NESTED``). It also pulls the files that some submodules keep in Git LFS
(``LFS``). Git LFS stores large files on a server of their own, and leaves a
short text in the repository in their place. This needs git-lfs.

Times. ninja, the program that runs the build, compiles a source again when
the source is newer than its result. A checkout gives every file the time of
the checkout, so ninja would compile everything again, also in a build tree
that a cache restored. With --touch, every file of each checked-out submodule
gets the time of the submodule's commit instead. That is before the build
tree was made, so ninja goes on where the last build stopped.

The command needs git.

Usage: python3 -m forge deps --checkout-submodules LAYER [--touch]
"""

import argparse
from collections.abc import Sequence
import os
import pathlib

from checks import git
from forge import github
from forge import layer_image

# The nested submodules a build needs, by the submodule that holds them. Open
# Image Denoise's external/composable_kernel is left out, since only its HIP
# device uses it.
NESTED = {
    "third_party/oidn": ("weights", "external/cutlass"),
}

# The submodules whose files are in Git LFS.
LFS = ("third_party/oidn/weights",)

_UPDATE = ("git", "submodule", "update", "--init", "--depth", "1")


def checkout(paths: Sequence[str]) -> None:
    """Checks out the given submodules at depth 1, with what they nest.

    Raises:
        StepError: git or git-lfs fails.
    """
    if git.call([*_UPDATE, "--", *paths]).returncode:
        shown = " ".join(paths)
        raise github.StepError(f"cannot check out {shown}")
    for path in paths:
        nested = NESTED.get(path, ())
        command = ["git", "-C", path, *_UPDATE[1:], "--", *nested]
        if nested and git.call(command).returncode:
            raise github.StepError(f"cannot check out the submodules of {path}")
    for path in LFS:
        if pathlib.Path(path).parent.as_posix() not in paths:
            continue
        if git.call(["git", "-C", path, "lfs", "pull"]).returncode:
            raise github.StepError(f"cannot pull the Git LFS files of {path}")


def checked_out() -> list[pathlib.Path]:
    """Returns the checked-out submodules, nested ones after their parent."""
    listing = git.run("submodule", "foreach", "--quiet", "--recursive", "pwd")
    return [pathlib.Path(line) for line in listing.splitlines()]


def touch(submodule: pathlib.Path) -> None:
    """Sets the times of a submodule's files to its commit time.

    The function leaves the submodule's .git alone. Of a symbolic link, the
    link gets the time, and the file that it points to keeps its own.
    """
    commit_time = int(
        git.run("-C", str(submodule), "log", "-1", "--format=%ct")
    )
    times = (commit_time, commit_time)
    os.utime(submodule, times, follow_symlinks=False)
    for directory, subdirectories, names in os.walk(submodule):
        if pathlib.Path(directory) == submodule:
            subdirectories[:] = [
                name for name in subdirectories if name != ".git"
            ]
            names = [name for name in names if name != ".git"]
        for name in [*subdirectories, *names]:
            os.utime(
                os.path.join(directory, name), times, follow_symlinks=False
            )


def main(argv: Sequence[str] | None = None) -> int:
    """Checks out the submodules of a layer, and touches them if asked.

    Args:
        argv: The arguments without the program name: ``--layer LAYER`` and
            optionally ``--touch``.

    Returns:
        The process exit status: 0.

    Raises:
        StepError: git fails.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--layer",
        required=True,
        choices=layer_image.LAYERS,
        help="the image layer",
    )
    parser.add_argument(
        "--touch",
        action="store_true",
        help="give the files of each submodule its commit time",
    )
    args = parser.parse_args(argv)
    checkout(layer_image.submodules_of(args.layer))
    if args.touch:
        for submodule in checked_out():
            touch(submodule)
    return 0
