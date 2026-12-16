# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""No arm64 ELF file may need SVE, except in functions selected at run time.

The check reads the AArch64 ELF files under the given files or directories.
It fails when one holds an SVE, SVE2 or SME instruction outside a function
selected at run time. Such a function runs only after the CPU is found to
have the extension. The arm64 image targets Armv8.2-A without SVE
(docs/adr/0060-linux-arm64-is-built-for-armv8-2-a.md). The Apple M1 and the
Neoverse N1 lack SVE, and GitHub's arm64 runners have it. So code that uses
SVE unconditionally runs in CI, and dies with SIGILL on the M1 or the N1.

The check skips files of other machines. It also fails when there is no ELF
file at all, as for a wrong path. It needs llvm-objdump. The check tells
llvm-objdump to decode SVE, SVE2, SVE2.1, SME and SME2 alike. The
instructions of an extension it is not given come out as <unknown>. The deps
workflow checks the arm64 deps image with it.

A function is selected at run time when its name says so, by one of two
conventions:

- A suffix ``_sve``, ``_sve2``, ``_sme`` or ``_sme2``. libaom names its SVE
  and SVE2 versions so, and calls them only when it detects SVE
  (CONFIG_RUNTIME_CPU_DETECT).
- A suffix ``_sve_length`` or ``_sme_length``, as FFmpeg's
  ``ff_aarch64_sve_length`` and ``ff_aarch64_sme_length``. FFmpeg calls them
  only once its CPU flags have SVE or SME.

The compiler's suffixes for a function's parts (.cold, .isra.0) may follow
either. Those are conventions, not a proof. A library that names or
dispatches otherwise needs its own pattern here.

Usage: python3 -m forge audit --no-sve PATH...
"""

import argparse
from collections import Counter
from collections.abc import Iterable, Sequence
import re
import subprocess

from forge import elf
from forge import github

# The names of the functions selected only after detecting SVE or SME. The
# pattern matches the suffix of the name, before those that the compiler
# gives to a function's parts (.cold, .isra.0).
RUNTIME_DISPATCHED = re.compile(r"_s(ve|me)(2|_length)?(\.|$)")
# An SVE instruction names one of these:
# - a Z (vector), P or PN (predicate) register;
# - the vector length scaling of an address (mul vl).
# Some SVE instructions name neither. They scale a general register by the
# vector length, or set the first-fault register. An example is the
# prologue's addvl sp, sp, #-N. SVE_MNEMONIC lists them. SME's streaming
# mode, its own vector length, its ZA array and SME2's ZT0 register count
# too.
SVE_OPERAND = re.compile(
    r"\b(z|p|pn)[0-9]{1,2}\b|\bmul vl\b|\bza([0-9]|\b)|\bzt0\b"
)
SVE_MNEMONIC = re.compile(
    r"^(addvl|addpl|rdvl|cnt[bhwd]|(sq|uq)?(inc|dec)[bhwd]|setffr"
    r"|smstart|smstop|addsvl|addspl|rdsvl)$"
)
# llvm-objdump's lines: a symbol that starts a function, and an instruction.
FUNCTION = re.compile(r"^[0-9a-f]+ <(.+)>:$")
INSTRUCTION = re.compile(r"^\s*[0-9a-f]+:\s+(\S+)\s*(.*)$")


def is_sve(mnemonic: str, operands: str) -> bool:
    """Returns whether an instruction, as llvm-objdump prints it, is SVE."""
    return bool(SVE_MNEMONIC.match(mnemonic) or SVE_OPERAND.search(operands))


def sve_functions(lines: Iterable[str]) -> Counter[str]:
    """Returns the SVE instructions of each function of a disassembly.

    Args:
        lines: The output of llvm-objdump --disassemble.

    Returns:
        The number of SVE instructions by function, for the functions that
        have any. The instructions before the first symbol count under "?".
    """
    counts: Counter[str] = Counter()
    function = "?"
    for line in lines:
        if match := FUNCTION.match(line):
            function = match.group(1)
        elif (match := INSTRUCTION.match(line)) and is_sve(*match.groups()):
            counts[function] += 1
    return counts


def disassembled_sve(path: str) -> Counter[str]:
    """Returns the SVE instructions of each function of an ELF file.

    Raises:
        StepError: llvm-objdump cannot start, or fails.
    """
    args = [
        "llvm-objdump",
        "--disassemble",
        "--no-show-raw-insn",
        "--mattr=+sve,+sve2,+sve2p1,+sme,+sme2",
        path,
    ]
    try:
        with subprocess.Popen(
            args,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            errors="replace",
        ) as process:
            assert process.stdout is not None
            counts = sve_functions(process.stdout)
    except OSError as error:
        raise github.StepError(f"{args[0]}: {error.strerror}") from error
    if process.returncode:
        raise github.StepError(f"llvm-objdump cannot disassemble {path}")
    return counts


def file_errors(path: str) -> list[str] | None:
    """Returns the error of one ELF file, if it needs SVE.

    Returns None when the file is not AArch64.

    Raises:
        StepError: llvm-objdump cannot start, or fails.
    """
    if elf.machine(path) != elf.EM_AARCH64:
        return None
    counts = disassembled_sve(path)
    unconditional = sorted(
        name for name in counts if not RUNTIME_DISPATCHED.search(name)
    )
    if not unconditional:
        return []
    total = sum(counts[name] for name in unconditional)
    names = ", ".join(unconditional)
    return [
        f"{path} needs SVE: {total} SVE instructions in functions not"
        f" selected at run time: {names}"
    ]


def check(paths: Sequence[str]) -> int:
    """Checks the AArch64 ELF files under the given paths.

    The function reports each error.

    Args:
        paths: Files or directories.

    Returns:
        0 when no AArch64 ELF file needs SVE and there is an ELF file; 1
        otherwise.

    Raises:
        StepError: llvm-objdump cannot start, or fails.
    """
    return elf.audit(
        paths,
        file_errors,
        lambda checked, count, shown: (
            f"Checked {checked} AArch64 ELF files of {count} under {shown}"
            " for SVE."
        ),
    )


def main(argv: Sequence[str] | None = None) -> int:
    """Checks that no AArch64 ELF file under the given paths needs SVE.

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
