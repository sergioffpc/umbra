# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra completion bash`` prints the bash completion of penumbra.

The script completes penumbra's commands and their options, as ``umbra
completion bash`` does for umbra's. The command writes the script from the
parser itself, so the script completes whatever options penumbra has.
Source it from ~/.bashrc:

    penumbra completion bash > ~/.local/share/penumbra/penumbra.bash
    echo 'source ~/.local/share/penumbra/penumbra.bash' >> ~/.bashrc
"""

import argparse

SCRIPT = """\
# bash completion of penumbra, written by `penumbra completion bash`.
_penumbra() {{
  local current="${{COMP_WORDS[COMP_CWORD]}}"
  local command="${{COMP_WORDS[1]}}"
  if [[ "${{COMP_CWORD}}" -eq 1 ]]; then
    mapfile -t COMPREPLY < <(compgen -W "{commands}" -- "${{current}}")
    return
  fi
  local words
  case "${{command}}" in
{cases}
    *) words="" ;;
  esac
  mapfile -t COMPREPLY < <(compgen -W "${{words}}" -- "${{current}}")
}}
complete -o default -F _penumbra penumbra
"""


def add_parser(commands: argparse._SubParsersAction) -> None:
    """Adds ``completion`` to penumbra's commands."""
    parser = commands.add_parser(
        "completion",
        help="print the bash script that completes penumbra",
        description="Prints the bash script that completes penumbra's"
        " commands and options.",
    )
    parser.add_argument("shell", choices=("bash",), help="the shell")
    parser.set_defaults(run=lambda arguments: completion(commands))


def words(parser: argparse.ArgumentParser) -> list[str]:
    """Returns a command's options and the choices of its arguments."""
    found = []
    for action in parser._actions:  # pylint: disable=protected-access
        found += [
            flag for flag in action.option_strings if flag.startswith("--")
        ]
        if not action.option_strings and action.choices:
            found += [str(choice) for choice in action.choices]
    return found


def completion(commands: argparse._SubParsersAction) -> int:
    """Prints the bash completion of penumbra's commands."""
    names = sorted(commands.choices)
    cases = "\n".join(
        f'    {name}) words="{" ".join(words(commands.choices[name]))}" ;;'
        for name in names
    )
    print(SCRIPT.format(commands=" ".join(names), cases=cases), end="")
    return 0
