# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The farm token. This file owns what it is and where it comes from.

The problem. Anyone who can call the engine can queue renders on the farm's
machines, and stop the renders of others. The engine listens on the network,
so any machine there can call it.

The solution. The farm token is a secret, a long random text. The engine,
the agents and the users' command lines all hold the same one. Every call
carries it, in the HTTP header ``Authorization: Bearer <token>``. The engine
refuses a call without it, or with another
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).

Each program takes the token from the first of these that is there:

1. the file that the option --token-file names;
2. the environment variable PENUMBRA_TOKEN, which holds the token itself;
3. the file that PENUMBRA_TOKEN_FILE names, or ~/.config/penumbra/token if
   the variable is not set.

A file that others could read would give the secret away. So penumbra refuses
a token file that gives any access to its group or to others, as umbra does
with the file of a cluster token.

The comparison. A comparison of two texts usually ends at the first letter
that differs. The more letters a guess has right, the longer it takes, and
someone who measures the time could find the token letter by letter. The
engine's comparison takes the same time wherever the texts differ.
"""

import hmac
import os
import pathlib
import stat

ENVIRONMENT = "PENUMBRA_TOKEN"
FILE_ENVIRONMENT = "PENUMBRA_TOKEN_FILE"
DEFAULT_FILE = pathlib.Path("~/.config/penumbra/token")


class TokenError(Exception):
    """There is no farm token, or its file cannot be read or is refused."""


def default_file() -> pathlib.Path:
    """Returns the token file of PENUMBRA_TOKEN_FILE, or the default one."""
    return pathlib.Path(
        os.environ.get(FILE_ENVIRONMENT) or DEFAULT_FILE
    ).expanduser()


def read_file(path: pathlib.Path) -> str:
    """Reads a token file that only its owner can read.

    Args:
        path: The file.

    Returns:
        The file's first line, without the spaces around it.

    Raises:
        TokenError: The file cannot be read, is empty, or grants its group
            or others any access.
    """
    try:
        mode = path.stat().st_mode
        if mode & (stat.S_IRWXG | stat.S_IRWXO):
            raise TokenError(
                f"the token file '{path}' can be read by others: make it its"
                f" owner's alone (chmod 600 '{path}')"
            )
        lines = path.read_text(encoding="utf-8").splitlines()
    except OSError as error:
        raise TokenError(
            f"cannot read the token file '{path}': {error.strerror}"
        ) from error
    token = lines[0].strip() if lines else ""
    if not token:
        raise TokenError(f"the token file '{path}' is empty")
    return token


def load(path: pathlib.Path | None = None) -> str:
    """Returns the farm token.

    Args:
        path: The token file of --token-file. None takes PENUMBRA_TOKEN, or
            else the file of default_file.

    Raises:
        TokenError: There is no token, or its file is refused.
    """
    if path is not None:
        return read_file(path)
    if os.environ.get(ENVIRONMENT):
        return os.environ[ENVIRONMENT]
    file = default_file()
    if not file.exists():
        raise TokenError(
            f"no farm token: set {ENVIRONMENT}, or write it to '{file}',"
            " readable by its owner alone"
        )
    return read_file(file)


def matches(given: str, token: str) -> bool:
    """Returns whether a token that a client gives is the farm's.

    Args:
        given: The client's token.
        token: The farm token.
    """
    return hmac.compare_digest(given.encode(), token.encode())


def header(token: str) -> dict[str, str]:
    """Returns the HTTP header that carries a token."""
    return {"Authorization": f"Bearer {token}"}
