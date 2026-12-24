# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""No ELF file may need the CUDA driver, except the modules loaded at run time.

The problem. The CUDA driver, libcuda.so.1, is the library by which a program
talks to an NVIDIA GPU. It comes with the GPU's driver, so a machine without
an NVIDIA GPU has none. A program that needs it does not start there, not
even to render on the CPU.

The solution. umbra keeps its GPU code in a module, a library of its own. It
loads the module as it runs, with dlopen, and goes on without it when it does
not load. So only such a module may need the driver. RUNTIME_MODULES names
them: umbra's GPU module, and those of its denoiser, OIDN.

The check fails when any other ELF file under the given files or directories
has libcuda.so.1 among its NEEDED entries, the libraries that a file needs
(forge/elf.py). It also fails when there is no ELF file at all, as for a
wrong path.

It needs llvm-readelf. ``python3 -m forge audit`` checks the build trees with
it, and the deps workflow checks the deps image.

Usage: python3 -m forge audit --no-libcuda PATH...
"""

import argparse
from collections.abc import Sequence
import fnmatch
import os
import re

from forge import elf

# File name patterns of the modules loaded at run time: umbra's GPU module
# and OIDN's GPU devices.
RUNTIME_MODULES = (
    "libumbra-gpu.so",
    "libOpenImageDenoise_device_*.so*",
)
LIBCUDA = re.compile(r"\[libcuda\.so(\.[0-9]+)*\]")


def is_runtime_module(path: str) -> bool:
    """Returns whether a file is a module loaded at run time, by its name."""
    name = os.path.basename(path)
    return any(
        fnmatch.fnmatchcase(name, pattern) for pattern in RUNTIME_MODULES
    )


def file_errors(path: str) -> list[str]:
    """Returns the error of one ELF file.

    A file that needs libcuda.so.1 has an error, unless it is a module loaded
    at run time. Such a module is reported as a note.

    Raises:
        StepError: llvm-readelf cannot start.
    """
    if not any(LIBCUDA.search(line) for line in elf.needed(path)):
        return []
    if is_runtime_module(path):
        print(f"{path} needs libcuda.so.1 (a module loaded at run time)")
        return []
    return [f"{path} needs libcuda.so.1; only modules loaded at run time may"]


def check(paths: Sequence[str]) -> int:
    """Checks the ELF files under the given paths, reporting each error.

    Args:
        paths: Files or directories.

    Returns:
        0 when only modules loaded at run time need libcuda.so.1 and there
        is an ELF file; 1 otherwise.

    Raises:
        StepError: llvm-readelf cannot start.
    """
    return elf.audit(
        paths,
        file_errors,
        lambda _, count, shown: (
            f"Checked {count} ELF files under {shown} for libcuda.so.1."
        ),
    )


def main(argv: Sequence[str] | None = None) -> int:
    """Checks that no ELF file under the given paths links the CUDA driver.

    Args:
        argv: The arguments without the program name: the paths.

    Returns:
        The process exit status: 0 when the check passes, 1 otherwise.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "paths", nargs="+", metavar="PATH", help="a file or directory"
    )
    return check(parser.parse_args(argv).paths)
