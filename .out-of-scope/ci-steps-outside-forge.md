# Workflow steps that call forge's modules directly

Every step of a workflow that runs a command runs one forge command, listed in
forge's table like the daily commands. Workflows do not call forge's Python
modules directly.

## Why this is out of scope

CONTRIBUTING.md asks that every step of the workflows that runs a command is
one forge command, so that anything CI does can be run the same way in the
devcontainer, with the same options and the same help. forge has one command
per domain, and a CI-only step is a flavor of that command, marked `ci=True`,
rather than a command of its own.

Calling the modules from the workflows would make two entry points to the same
work: one that `python3 -m forge help` shows and one that only the workflows
know. A developer chasing a CI failure could no longer find, in forge's help,
the command that failed.

Hiding the `ci=True` flavors from help and completion, and removing fields of
`Options` that nothing reads, is welcome.

## Prior requests

- #1651: "Simplify forge's command line: workflows call the modules, and the table keeps the daily commands"
