# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The ELF files under some paths, and the libraries they need.

ELF is the format of Linux's programs and libraries (Executable and Linkable
Format). An ELF file holds machine code, and beside it what the system needs
to run it.

Why umbra checks its ELF files. A program rarely holds all its code. The
file names other files, its shared libraries, and Linux loads them when the
program starts. If one is missing, the program does not start. The machine
that builds umbra has every library, so nothing goes wrong there. It goes
wrong on a user's machine. So forge reads what each file needs, and refuses
the wrong needs. Three modules hold the rules: ``no_gcc_runtime``,
``no_libcuda`` and ``no_sve``. This module holds what they share: how to find
the ELF files, how to read them, and the loop over them (audit).

A file is an ELF file when it starts with four given bytes, 0x7F and "ELF",
its magic number. The module takes regular files, and no symbolic links.

The module reads three things of an ELF file:

- its machine, the kind of processor its code is for, from its header, the
  fixed fields at its start;
- its NEEDED entries, with llvm-readelf. Each names one library that the
  file itself needs;
- the libraries it loads, with ldd. These are the needed ones, those that
  they need, and so on:

    umbra ──NEEDED──▶ liba.so ──NEEDED──▶ libb.so
      └────────────── ldd lists both ────────┘

  ldd also says "not found" of a library that the machine lacks.

Source:

- "System V Application Binary Interface", chapters 4 and 5; the header of an
  object file and its dynamic section.
"""

from collections.abc import Callable, Iterator, Sequence
import os
import subprocess
import sys

from forge import github

MAGIC = b"\x7fELF"
# Where the header holds the file's byte order, e_ident[EI_DATA], and its two
# values. The byte order says which byte of a number comes first in the file:
# the lowest one (LSB, little-endian) or the highest one (MSB, big-endian).
EI_DATA = 5
ELFDATA2LSB = 1
ELFDATA2MSB = 2
# Where the header holds the machine, e_machine, a number of 2 bytes.
E_MACHINE = 18
# The e_machine of arm64 (AArch64).
EM_AARCH64 = 183


def files(paths: Sequence[str]) -> Iterator[str]:
    """Yields the ELF files under the given files or directories.

    A path that does not exist is reported on stderr and skipped. Symbolic
    links are not followed.

    Args:
        paths: Files or directories.
    """
    for top in paths:
        if not os.path.lexists(top):
            print(f"forge: {top}: No such file or directory", file=sys.stderr)
            continue
        if os.path.islink(top):
            continue
        if not os.path.isdir(top):
            if is_elf(top):
                yield top
            continue
        for directory, _, names in os.walk(top):
            for name in sorted(names):
                path = os.path.join(directory, name)
                if not os.path.islink(path) and is_elf(path):
                    yield path


def is_elf(path: str) -> bool:
    """Returns whether a regular file starts with the ELF magic number."""
    if not os.path.isfile(path):
        return False
    try:
        with open(path, "rb") as file:
            return file.read(len(MAGIC)) == MAGIC
    except OSError:
        return False


def machine(path: str) -> int | None:
    """Returns the e_machine of an ELF file's header.

    The function reads it in the byte order that e_ident[EI_DATA] gives. It
    returns None when the header cannot be read.
    """
    end = E_MACHINE + 2
    try:
        with open(path, "rb") as file:
            header = file.read(end)
    except OSError:
        return None
    if len(header) < end or header[EI_DATA] not in (ELFDATA2LSB, ELFDATA2MSB):
        return None
    order = "little" if header[EI_DATA] == ELFDATA2LSB else "big"
    return int.from_bytes(header[E_MACHINE:end], order)


def audit(
    paths: Sequence[str],
    file_errors: Callable[[str], list[str] | None],
    summary: Callable[[int, int, str], str],
) -> int:
    """Checks the ELF files under the given paths with one rule.

    The function reports each error. It also fails when there is no ELF file
    at all. The path is then most likely wrong, and a check of nothing must
    not pass.

    Args:
        paths: Files or directories.
        file_errors: The rule: the errors of one ELF file, or None when the
            rule skips it.
        summary: The closing line, from the number of files the rule
            checked, the number of ELF files and the paths as shown.

    Returns:
        0 when no file has an error and there is an ELF file; 1 otherwise.

    Raises:
        StepError: What file_errors raises.
    """
    status = 0
    count = 0
    checked = 0
    for path in files(paths):
        count += 1
        errors = file_errors(path)
        if errors is None:
            continue
        checked += 1
        for message in errors:
            github.error(message)
            status = 1
    shown = " ".join(paths)
    if not count:
        github.error(f"no ELF file under {shown}")
        status = 1
    print(summary(checked, count, shown), flush=True)
    return status


def run(args: Sequence[str]) -> subprocess.CompletedProcess[str]:
    """Runs a tool, capturing its standard output and discarding its errors.

    Raises:
        StepError: The tool cannot start.
    """
    try:
        return subprocess.run(
            args,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            errors="replace",
            check=False,
        )
    except OSError as error:
        raise github.StepError(f"{args[0]}: {error.strerror}") from error


def needed(path: str) -> list[str]:
    """Returns the NEEDED lines of an ELF file's dynamic section.

    The dynamic section is the part that lists what the file needs as it is
    loaded. A file without one needs no library.

    Raises:
        StepError: llvm-readelf cannot start.
    """
    output = run(["llvm-readelf", "--dynamic", path]).stdout
    return [line for line in output.splitlines() if "(NEEDED)" in line]


def loaded(path: str) -> list[str] | None:
    """Returns the lines of ldd for an ELF file.

    Returns:
        The libraries that the file loads, one line each. None when ldd
        fails, as on a file that is not dynamically linked: an object, or a
        static program.

    Raises:
        StepError: ldd cannot start.
    """
    result = run(["ldd", path])
    return None if result.returncode else result.stdout.splitlines()


def joined(lines: Sequence[str]) -> str:
    """Returns lines as one, their words separated by single spaces."""
    return " ".join(" ".join(lines).split())
