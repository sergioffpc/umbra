# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The bash completion script of forge, written from the table of commands.

In bash, the Tab key completes the word being typed. bash knows the names of
files. For the options of a program, it needs a function that the program's
author wrote. This module writes that function for forge, from the table of
commands (forge/commands.py), so that it never misses an option.

For example, the user types ``forge check --preset a`` and presses Tab:

1. bash calls the function, ``_forge_complete``, with the words of the command
   line in the array COMP_WORDS.
2. ``_forge_complete`` finds the command, check, and the word before the one
   being typed, --preset.
3. ``_forge_candidates`` picks the words that may stand there, the presets:
   debug, release, asan, tsan and rtsan.
4. bash's ``compgen`` keeps those that start with ``a``. The function leaves
   them in the array COMPREPLY, and bash completes the word to ``asan``.

The script completes ``forge`` and ``python3 -m forge``. The devcontainer
defines ``forge`` as an alias of ``python3 -m forge``. The script completes
these words:

- the commands, and ``help``;
- each command's flavors and options;
- the values of the options and arguments that have a fixed set, such as
  the presets, the CTest labels, the bench suites and the shells.

Any other value completes as a file name. The script holds the table's data
in shell functions, one ``case`` for each command or option (case_function).

Usage: python3 -m forge completion bash
"""

import argparse
from collections.abc import Sequence
import shlex

from forge import commands

SHELLS = ("bash",)


def words(values: Sequence[str]) -> str:
    """Returns values as one single-quoted shell word, separated by spaces."""
    return shlex.quote(" ".join(values))


def command_words() -> list[str]:
    """Returns the words that complete the command: each command, and help."""
    return [command.name for command in commands.COMMANDS] + ["help"]


def case_function(name: str, doc: str, cases: dict[str, Sequence[str]]) -> str:
    """Returns a shell function that prints the words of a case.

    The function's arguments, joined by a space, select the case. For
    example, ``_forge_values check --preset`` prints the presets.

    Args:
        name: The function's name.
        doc: The comment above it in the script.
        cases: The words that each case prints, by the arguments that select
            it.
    """
    lines = [f"# {doc}", f"{name}() {{", '  case "$*" in']
    for pattern, values in cases.items():
        lines.append(f"    {shlex.quote(pattern)}) echo {words(values)} ;;")
    lines += ["  esac", "}"]
    return "\n".join(lines)


def shared() -> str:
    """Returns the shell functions that hold the table's data.

    The functions also choose the candidates.
    """
    options = {
        command.name: [flag for arg in command.args() for flag in arg.flags]
        + ["-h", "--help"]
        for command in commands.COMMANDS
    }
    values = {
        f"{command.name} {flag}": arg.values
        for command in commands.COMMANDS
        for arg in command.args()
        if arg.flags and arg.values
        for flag in arg.flags
    }
    positionals = {
        command.name: arg.values
        for command in commands.COMMANDS
        for arg in command.args()
        if not arg.flags and arg.values
    }
    positionals["help"] = [command.name for command in commands.COMMANDS]
    free = {
        f"{command.name} {flag}": ["file"]
        for command in commands.COMMANDS
        for arg in command.args()
        if arg.flags and not arg.switch and not arg.values
        for flag in arg.flags
    }
    return "\n\n".join(
        [
            case_function(
                "_forge_options",
                "Prints the flavors and options of the command $1.",
                options,
            ),
            case_function(
                "_forge_values",
                "Prints the values of the option $2 of the command $1.",
                values,
            ),
            case_function(
                "_forge_positionals",
                "Prints the values of the arguments of the command $1.",
                positionals,
            ),
            case_function(
                "_forge_free",
                "Prints file when the option $2 of the command $1 takes a"
                " value of no fixed set.",
                free,
            ),
            f"""\
# Prints the candidates for the word $1, after the word $2, of the command
# $3, empty when the word is the command's; returns 1 when the word is a
# file name.
_forge_candidates() {{
  local cur="$1"
  local prev="$2"
  local command="$3"
  local candidates
  if [[ -z "${{command}}" ]]; then
    echo {words(command_words())}
    return 0
  fi
  if [[ -n "$(_forge_free "${{command}}" "${{prev}}")" ]]; then
    return 1
  fi
  candidates="$(_forge_values "${{command}}" "${{prev}}")"
  if [[ -z "${{candidates}}" && "${{cur}}" == -* ]]; then
    candidates="$(_forge_options "${{command}}")"
  fi
  if [[ -z "${{candidates}}" && "${{prev}}" != -* ]]; then
    candidates="$(_forge_positionals "${{command}}")"
  fi
  [[ -n "${{candidates}}" ]] || return 1
  echo "${{candidates}}"
}}""",
        ]
    )


BASH_ENTRY = """\
# Completes the words of forge, or of python3 -m forge; for python3 with
# anything else, completes as bash-completion does for python3 when it has
# loaded its completion, and file names otherwise.
_forge_complete() {
  local start=1
  if [[ "${COMP_WORDS[0]}" != forge ]]; then
    if [[ "${COMP_WORDS[1]-}" != -m || "${COMP_WORDS[2]-}" != forge ]]; then
      COMPREPLY=()
      if declare -F _comp_cmd_python > /dev/null; then
        _comp_cmd_python "$@"
      elif declare -F _python > /dev/null; then
        _python "$@"
      fi
      return 0
    fi
    start=3
  fi
  COMPREPLY=()
  (( COMP_CWORD >= start )) || return 0
  local cur="${COMP_WORDS[COMP_CWORD]}"
  local prev=""
  local command=""
  if (( COMP_CWORD > start )); then
    prev="${COMP_WORDS[COMP_CWORD - 1]}"
    command="${COMP_WORDS[start]}"
  fi
  local candidates
  candidates="$(_forge_candidates "${cur}" "${prev}" "${command}")" \\
    || return 0
  local word
  while IFS='' read -r word; do
    COMPREPLY+=("${word}")
  done < <(compgen -W "${candidates}" -- "${cur}")
}

complete -o bashdefault -o default -F _forge_complete forge python3
"""


def script(shell: str) -> str:
    """Returns the completion script of a shell of SHELLS."""
    header = (
        f"# The completion of forge for {shell}, written by"
        f" python3 -m forge completion {shell}.\n"
        "# Completes the alias forge and python3 -m forge.\n"
    )
    return f"{header}\n{shared()}\n\n{BASH_ENTRY}"


def main(argv: Sequence[str] | None = None) -> int:
    """Prints the completion script of a shell.

    Args:
        argv: The shell, bash.

    Returns:
        The process exit status, 0.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("shell", choices=SHELLS)
    args = parser.parse_args(argv)
    print(script(args.shell), end="")
    return 0
