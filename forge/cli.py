# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The forge command line, parsed and helped from the table of commands.

``commands.COMMANDS`` is a table: it holds each command with its flavors,
their options and their help. A flavor is one way to run a command
(forge/commands.py). This module turns the table into a command line, so that
a new entry in the table is all that a new command needs:

  COMMANDS ──┬──> the parser of the command line
             ├──> the help: the listing, and a page for each command
             └──> the shell completion (forge.completion)

From a command line to its steps:

1. argparse, Python's parser of command lines, reads the command and its
   options, and refuses what the table does not have. Each command is a
   subcommand of argparse. The flags that select a flavor exclude one another,
   so ``check --all --penumbra`` is a usage error.
2. The flag given selects the flavor, or the command's default flavor runs
   (selected_flavor).
3. argparse knows the options of a command, and not which flavor takes which.
   So check_flavor refuses an option that the flavor does not take, as in
   ``check --all --preset asan``. The error names both.
4. The values given fill an Options (options_of), from which the flavor
   writes its steps. ``main`` runs them.

A usage error exits 2.

The help is written here too:

- the listing of the commands: ``python3 -m forge``, ``--help`` or
  ``help``;
- the help of each command: ``help COMMAND`` or ``COMMAND --help``.
"""

import argparse
from collections.abc import Callable, Sequence
import dataclasses
import sys
import textwrap

from forge import commands
from forge import github

PROG = "python3 -m forge"
USAGE = f"{PROG} COMMAND [OPTION...]\n       {PROG} help [COMMAND]"
DESCRIPTION = (
    "Builds, tests and checks Umbra through the CMake presets and the shared"
    " checks, locally and in CI. A command has one flavor per way to run it:"
    " the flavors that a flag selects exclude one another."
)
EPILOG = (
    "Every step is echoed to stderr, prefixed with '+ ', before it runs, and a"
    " command stops at the first step that fails, with its exit status. Under"
    " GitHub Actions errors are annotations; elsewhere they are 'error:'"
    " lines on stderr. What is marked (CI) needs the variables of a GitHub"
    " Actions run, and fails when they are not set. A usage error exits 2."
)
# The width that the help is wrapped to, and the column where its
# descriptions start.
WIDTH = 79
COLUMN = 26
# The Options fields, which the options of the command line fill.
FIELDS = frozenset(field.name for field in dataclasses.fields(commands.Options))


def key(arg: commands.Arg) -> str:
    """Returns the attribute of the parsed namespace that holds an argument.

    The namespace is the object where argparse puts the values it read. The
    attribute is the argument's field of Options. A flavor's flag that names
    no field has an attribute of its own, such as ``flavor_all`` for --all.
    """
    if arg.dest:
        return arg.dest
    return "flavor_" + arg.flags[-1].lstrip("-").replace("-", "_")


def wrap(text: str, indent: str = "") -> str:
    """Returns text wrapped to WIDTH, each line indented."""
    return textwrap.fill(
        text, WIDTH, initial_indent=indent, subsequent_indent=indent
    )


def arg_usage(arg: commands.Arg) -> str:
    """Returns how an argument is written in a usage line.

    The argument shows its short flag. It is bracketed unless it is
    required.
    """
    text = arg.usage()
    if not arg.flags:
        return text
    text = text.replace(arg.flags[-1], arg.flags[0], 1)
    return text if arg.required else f"[{text}]"


def flavor_usage(command: commands.Command, flavor: commands.Flavor) -> str:
    """Returns the usage of a flavor, after the program.

    The arguments of which exactly one is needed are grouped.
    """
    parts = [command.name]
    if flavor.flag is not None:
        parts.append(flavor.flag.usage())
    group = []
    for arg in flavor.args:
        if arg.flags and arg.flags[-1] in flavor.one_of:
            if not group:
                parts.append("")
            group.append(arg.usage())
        else:
            parts.append(arg_usage(arg))
    if group:
        parts[parts.index("")] = "(" + " | ".join(group) + ")"
    return " ".join(parts)


def usage(command: commands.Command) -> str:
    """Returns the usage of a command: a line per flavor, wrapped."""
    indent = " " * len("usage: ")
    lines = [
        textwrap.fill(
            f"{PROG} {flavor_usage(command, flavor)}",
            WIDTH - len(indent),
            subsequent_indent="    ",
            break_on_hyphens=False,
        )
        for flavor in command.flavors
    ]
    return "\n".join(lines).replace("\n", "\n" + indent)


def ci_mark(ci: bool) -> str:
    """Returns the mark of what only CI runs."""
    return " (CI)" if ci else ""


def flavors_line(command: commands.Command) -> str:
    """Returns the flavors of a command for the listing.

    The options of its default flavor come first, then the flag of each
    other flavor.
    """
    parts = []
    for flavor in command.flavors:
        if flavor.flag is None:
            options = " ".join(
                arg_usage(arg)
                for arg in flavor.args
                if arg is not commands.VERBOSE
            )
            if options:
                parts.append(options)
        else:
            parts.append(flavor.flag.usage() + ci_mark(flavor.ci))
    return " | ".join(parts)


def listing() -> str:
    """Returns the listing of the commands, their summaries and flavors."""
    lines = [f"usage: {USAGE}", "", wrap(DESCRIPTION), "", "commands:"]
    indent = " " * 15
    for command in commands.COMMANDS:
        summary = command.summary + ci_mark(command.ci)
        head = f"  {command.name:<12} "
        lines.append(
            textwrap.fill(
                summary,
                WIDTH,
                initial_indent=head,
                subsequent_indent=indent,
            )
        )
        flavors = flavors_line(command)
        if flavors:
            lines.append(wrap(flavors, indent + "  "))
    lines += [
        "",
        wrap(
            f"'{PROG} help COMMAND' or '{PROG} COMMAND --help' says what a"
            " command's flavors do, with their options and an example of"
            " each."
        ),
        "",
        wrap(EPILOG),
    ]
    return "\n".join(lines) + "\n"


def arg_help(arg: commands.Arg) -> str:
    """Returns the help of an argument: its names, then what it does."""
    if arg.flags:
        names = ", ".join((*arg.flags[:-1], arg.usage()))
    else:
        names = arg.value_names()[0]
    text = arg.help
    if (
        arg.choices
        and arg.metavar
        and not any(choice in text for choice in arg.choices)
    ):
        choices = ", ".join(arg.choices)
        text += f": {choices}"
    if len(names) + 4 > COLUMN:
        return f"    {names}\n" + wrap(text, " " * COLUMN)
    return textwrap.fill(
        text,
        WIDTH,
        initial_indent=f"    {names:<{COLUMN - 4}}",
        subsequent_indent=" " * COLUMN,
    )


def command_help(command: commands.Command) -> str:
    """Returns the help of a command.

    The help gives the command's usage, then each flavor. A flavor shows
    what it does and derives, its options and an example.
    """
    lines = [f"usage: {usage(command)}", ""]
    lines.append(wrap(command.summary + ci_mark(command.ci)))
    for flavor in command.flavors:
        lines += [
            "",
            textwrap.fill(
                flavor_usage(command, flavor) + ci_mark(flavor.ci),
                WIDTH,
                subsequent_indent="    ",
                break_on_hyphens=False,
            ),
        ]
        text = " ".join(
            part for part in (flavor.summary, flavor.details) if part
        )
        lines.append(wrap(text, "  "))
        args = [arg for arg in (flavor.flag, *flavor.args) if arg is not None]
        if args:
            lines.append("")
            lines += [arg_help(arg) for arg in args]
        example = " ".join(
            part for part in (PROG, command.name, flavor.example) if part
        )
        lines += ["", f"  example: {example}"]
    return "\n".join(lines) + "\n"


class HelpAction(argparse.Action):
    """-h and --help: prints a help written from the table, and exits 0."""

    def __init__(self, option_strings: Sequence[str], dest: str, text: str):
        super().__init__(
            option_strings,
            dest,
            nargs=0,
            default=argparse.SUPPRESS,
            help="show this help and exit",
        )
        self.text = text

    def __call__(self, owner, namespace, values, option_string=None):
        del namespace, values, option_string  # The help needs none of them.
        print(self.text, end="")
        owner.exit()


def left_out_or(
    choices: Sequence[str], parse: Callable[[str], object]
) -> Callable[[str], object]:
    """Returns the type of a positional that may be left out.

    The type refuses a value outside the choices, as argparse's choices do.
    It converts the other values with parse.

    In argparse, a type is a function that turns the text of a value into the
    value. argparse before Python 3.12 calls it even for a positional left
    out, on the default. That default is SUPPRESS, a string that means "store
    nothing". The type returns it as it is, neither checked nor converted.
    """

    def checked(value: str) -> object:
        if value == argparse.SUPPRESS:
            return value
        if choices and value not in choices:
            raise argparse.ArgumentTypeError(
                f"invalid choice: {value!r} (choose from "
                + ", ".join(repr(choice) for choice in choices)
                + ")"
            )
        return parse(value)

    return checked


def add_argument(target, arg: commands.Arg) -> None:
    """Adds an argument of the table to a parser or a group.

    An argument that is not given is absent from the namespace, rather than
    there with a default. So check_flavor can tell what the user gave.
    """
    kwargs: dict = {"default": argparse.SUPPRESS, "help": arg.help}
    if arg.switch:
        kwargs["action"] = "store_true"
    else:
        # The type checks a positional that may be left out against its
        # choices. argparse before Python 3.12 also checks the default of a
        # positional left out, and SUPPRESS is not among the choices.
        optional_positional = arg.nargs == "?" and not arg.flags
        if arg.choices and not optional_positional:
            kwargs["choices"] = arg.choices
        if arg.metavar:
            kwargs["metavar"] = arg.metavar
        if arg.nargs is not None:
            kwargs["nargs"] = arg.nargs
        if arg.nargs == "?" and arg.flags:
            kwargs["const"] = None
        kwargs["type"] = (
            left_out_or(arg.choices or (), arg.parse)
            if optional_positional
            else arg.parse
        )
    if arg.flags:
        target.add_argument(*arg.flags, dest=key(arg), **kwargs)
    else:
        target.add_argument(key(arg), **kwargs)


def parser() -> argparse.ArgumentParser:
    """Returns the parser of the forge command line."""
    root = argparse.ArgumentParser(
        prog=PROG, usage=USAGE, add_help=False, allow_abbrev=False
    )
    root.add_argument("-h", "--help", action=HelpAction, text=listing())
    subcommands = root.add_subparsers(
        dest="name", metavar="COMMAND", required=True
    )
    for command in commands.COMMANDS:
        sub = subcommands.add_parser(
            command.name,
            usage=usage(command),
            add_help=False,
            allow_abbrev=False,
        )
        sub.add_argument(
            "-h", "--help", action=HelpAction, text=command_help(command)
        )
        flags = {flavor.flag.flags for flavor in command.flavors if flavor.flag}
        group = (
            sub.add_mutually_exclusive_group(required=command.default is None)
            if flags
            else None
        )
        for arg in command.args():
            add_argument(group if arg.flags in flags else sub, arg)
        sub.set_defaults(command=command, usage_error=sub.error)
    return root


def selected_flavor(
    command: commands.Command, namespace: argparse.Namespace
) -> commands.Flavor:
    """Returns the flavor that the command line selects."""
    for flavor in command.flavors:
        if flavor.flag is not None and hasattr(namespace, key(flavor.flag)):
            return flavor
    assert command.default is not None  # argparse requires a flavor flag.
    return command.default


def check_flavor(
    error: Callable[[str], None],
    command: commands.Command,
    flavor: commands.Flavor,
    namespace: argparse.Namespace,
) -> None:
    """Fails with a usage error when the options given do not fit the flavor.

    There are three such errors: an option that the flavor does not take, a
    required option that is missing, and none or several of the options of
    which the flavor needs exactly one.
    """
    taken = {key(arg) for arg in flavor.args}
    if flavor.flag is not None:
        taken.add(key(flavor.flag))
    for arg in command.args():
        if key(arg) in taken or not hasattr(namespace, key(arg)):
            continue
        if flavor.flag is not None:
            error(
                f"argument {arg.name}: not allowed with argument {flavor.name}"
            )
        owners = [
            other.name
            for other in command.flavors
            if arg is other.flag or arg in other.args
        ]
        either = " or ".join(owners)
        error(f"argument {arg.name}: only with {either}")
    head = flavor.name or command.name
    for arg in flavor.args:
        if arg.required and not hasattr(namespace, key(arg)):
            error(f"argument {head}: needs {arg.usage()}")
    if flavor.one_of:
        args = {a.flags[-1]: a for a in flavor.args}
        given = [f for f in flavor.one_of if hasattr(namespace, key(args[f]))]
        if len(given) != 1:
            one_of = ", ".join(flavor.one_of)
            error(f"argument {head}: needs exactly one of {one_of}")


def options_of(
    flavor: commands.Flavor, namespace: argparse.Namespace
) -> commands.Options:
    """Returns the Options that the command line gives the flavor."""
    values = {}
    for arg in (flavor.flag, *flavor.args):
        if arg is None or key(arg) not in FIELDS:
            continue
        if hasattr(namespace, key(arg)):
            given = getattr(namespace, key(arg))
            values[key(arg)] = (
                tuple(given) if isinstance(given, list) else given
            )
    if "preset" in values:
        values["preset"] = commands.Preset(values["preset"])
    return commands.Options(**values)


def steps(argv: Sequence[str]) -> list[commands.Step]:
    """Returns the steps of a command line, without running them.

    Exits 2 with a usage error when the command line is invalid. Exits 0
    after printing a help that the command line asks for.
    """
    root = parser()
    namespace = root.parse_args(argv)
    command = namespace.command
    flavor = selected_flavor(command, namespace)
    check_flavor(namespace.usage_error, command, flavor, namespace)
    return flavor.steps(options_of(flavor, namespace))


def main(
    argv: Sequence[str] | None = None,
    execute: Callable[[Sequence[commands.Step]], int] = commands.execute,
) -> int:
    """Runs the forge command given on the command line.

    Args:
        argv: The command and its options; ``sys.argv[1:]`` when None.
        execute: Runs the steps of the command and returns the exit status.

    Returns:
        The process exit status:
        - 0 when every step passes;
        - the status of the step that fails;
        - 1, reported as an error, when the steps cannot be written
          (``github.StepError``), such as for a flavor whose variables are
          not set;
        - 2 for a usage error.
    """
    args = list(sys.argv[1:] if argv is None else argv)
    if not args or args == ["help"]:
        print(listing(), end="")
        return 0
    if args[0] == "help":
        names = {command.name: command for command in commands.COMMANDS}
        if len(args) != 2 or args[1] not in names:
            asked = " ".join(args[1:])
            choices = ", ".join(names)
            parser().error(
                f"help: no command {asked!r} (choose from {choices})"
            )
        print(command_help(names[args[1]]), end="")
        return 0
    try:
        command_steps = steps(args)
    except github.StepError as error:
        github.error(str(error))
        return 1
    return execute(command_steps)
