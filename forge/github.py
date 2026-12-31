# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""GitHub Actions: annotations, step outputs, the event and the GitHub CLI.

GitHub Actions is the service that runs umbra's CI on GitHub's machines. The
words that forge uses for it:

- An event, such as a push or a new pull request, starts a workflow, a file
  of .github/workflows/. Each start is a run.
- A run has jobs. Each job gets a machine of its own, and jobs can run side
  by side.
- A job has steps, which run one after the other. A step runs a command, most
  often one of forge.

  event ──▶ run ──┬──▶ job ──▶ step ──▶ step
                  └──▶ job ──▶ step ──▶ step

A command tells GitHub things in three ways. This module writes them, and
also reads the event and runs gh, GitHub's command line. Outside CI there is
no GitHub to tell, so each way has another form there, and the commands also
run by hand:

- An annotation is a message that GitHub shows on the run's page, and beside
  the line of code that it is about. Under GitHub Actions
  (``GITHUB_ACTIONS`` set), it is a line on stdout that GitHub reads, a
  workflow command, such as ``::error file=PATH::MESSAGE``. Elsewhere it is
  a plain ``error: MESSAGE`` line on stderr.
- A step output is a named value that later steps and jobs can read. It is
  appended to the file named by ``GITHUB_OUTPUT``, or printed as
  ``NAME=VALUE`` when there is none.
- The job's summary is a page of Markdown on the run's page. It is appended
  to the file named by ``GITHUB_STEP_SUMMARY``, or printed.
"""

from collections.abc import Mapping, Sequence
import json
import os
import pathlib
import subprocess
import sys
from typing import Any

from checks import git


class StepError(Exception):
    """A step cannot run, because a variable of the run or a tool is missing.

    The variable may be GitHub Actions' or ClusterFuzzLite's. A ``Call`` step
    may raise the error, or a flavor while it writes its steps (forge.cli).
    Either reports it as an error and fails with exit status 1.
    """


def in_actions() -> bool:
    """Returns whether the process runs in a GitHub Actions job."""
    return bool(os.environ.get("GITHUB_ACTIONS"))


def escape_data(text: str) -> str:
    """Escapes the message of a workflow command.

    The command is one line, so a line break in the message becomes a code.
    So does the percent sign, which starts each code.
    """
    return text.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")


def escape_property(text: str) -> str:
    """Escapes a property value of a workflow command.

    A colon and a comma separate the properties, so they become codes too.
    """
    return escape_data(text).replace(":", "%3A").replace(",", "%2C")


def annotate(
    level: str, message: str, properties: Mapping[str, str | None]
) -> None:
    """Prints an annotation.

    Args:
        level: ``error``, ``warning`` or ``notice``.
        message: The message.
        properties: The properties of the annotation (``file``, ``title``);
            those that are None are left out.
    """
    present = {name: value for name, value in properties.items() if value}
    if in_actions():
        fields = ",".join(
            f"{name}={escape_property(value)}"
            for name, value in present.items()
        )
        separator = " " if fields else ""
        print(f"::{level}{separator}{fields}::{escape_data(message)}")
        sys.stdout.flush()
        return
    prefix = "".join(f"{value}: " for value in present.values())
    print(f"{level}: {prefix}{message}", file=sys.stderr, flush=True)


def error(
    message: str, *, file: str | None = None, title: str | None = None
) -> None:
    """Prints an error annotation, on a file or with a title if given."""
    annotate("error", message, {"file": file, "title": title})


def warning(message: str, *, file: str | None = None) -> None:
    """Prints a warning annotation, on a file if given."""
    annotate("warning", message, {"file": file})


def notice(message: str, *, title: str | None = None) -> None:
    """Prints a notice annotation, with a title if given."""
    annotate("notice", message, {"title": title})


def set_output(name: str, value: str) -> None:
    """Sets an output of the current step.

    Args:
        name: The output's name.
        value: Its value, on one line.
    """
    path = os.environ.get("GITHUB_OUTPUT")
    if not path:
        print(f"{name}={value}", flush=True)
        return
    with open(path, "a", encoding="utf-8") as outputs:
        outputs.write(f"{name}={value}\n")


def write_summary(markdown: str) -> None:
    """Appends Markdown to the job's summary, or prints it outside a job."""
    path = os.environ.get("GITHUB_STEP_SUMMARY")
    if not path:
        print(markdown, end="", flush=True)
        return
    with open(path, "a", encoding="utf-8") as summary:
        summary.write(markdown)


def table_cell(text: str) -> str:
    """Returns text as the content of a cell of a Markdown table.

    The text is joined on one line, and its pipes are escaped.
    """
    return " ".join(text.split()).replace("|", "\\|")


def variable(name: str) -> str:
    """Returns a variable that GitHub Actions sets.

    Args:
        name: The variable's name, for example ``GITHUB_REPOSITORY``.

    Raises:
        StepError: The variable is unset or empty.
    """
    value = os.environ.get(name)
    if not value:
        raise StepError(
            f"{name} is not set: this command runs in a GitHub Actions job"
        )
    return value


def package_image(package: str) -> str:
    """Returns the image of a container package of the repository's owner.

    Args:
        package: The package's name, for example ``umbra-deps``.

    Returns:
        ``ghcr.io/<owner>/<package>``, the owner lowercased as image
        references require.

    Raises:
        StepError: GITHUB_REPOSITORY_OWNER is unset.
    """
    owner = variable("GITHUB_REPOSITORY_OWNER").lower()
    return f"ghcr.io/{owner}/{package}"


def event() -> dict[str, Any]:
    """Returns the payload of the event that started the workflow run.

    Raises:
        StepError: GITHUB_EVENT_PATH is unset.
    """
    path = variable("GITHUB_EVENT_PATH")
    with open(path, encoding="utf-8") as payload:
        return json.load(payload)


def run_gh(args: Sequence[str], **kwargs: Any) -> Any:
    """Runs the GitHub CLI and returns its subprocess.CompletedProcess.

    Its standard error passes through. gh authenticates with ``GH_TOKEN``.

    Args:
        args: The gh arguments, for example ``"api", "repos/..."``.
        **kwargs: The other arguments of subprocess.run, such as stdout.

    Raises:
        StepError: gh cannot start or exits with a non-zero status.
    """
    command = ["gh", *args]
    try:
        result = subprocess.run(
            command, cwd=git.REPO_ROOT, check=False, **kwargs
        )
    except OSError as error_:
        raise StepError(f"gh: {error_.strerror}") from error_
    if result.returncode:
        program = " ".join(command[:3])
        raise StepError(f"{program} exited with status {result.returncode}")
    return result


def gh(*args: str, stdin: str | None = None) -> str:
    """Runs the GitHub CLI and returns its standard output.

    Args:
        *args: The gh arguments, for example ``"api", "repos/..."``.
        stdin: Text written to gh's standard input, if any, for example the
            body of ``gh api --input -``.

    Raises:
        StepError: gh cannot start or exits with a non-zero status.
    """
    return run_gh(args, input=stdin, stdout=subprocess.PIPE, text=True).stdout


def gh_download(path: pathlib.Path, *args: str) -> None:
    """Runs the GitHub CLI and writes its standard output to a file.

    The output is bytes, such as the archive of ``gh api .../zip``.

    Args:
        path: The file to write.
        *args: The gh arguments.

    Raises:
        StepError: gh cannot start or exits with a non-zero status.
    """
    with open(path, "wb") as output:
        run_gh(args, stdout=output)
