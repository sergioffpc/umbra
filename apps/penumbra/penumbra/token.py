# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The farm token, which the engine, its agents and its clients share.

The engine answers nothing without the farm token
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md). Each
program reads the token from PENUMBRA_TOKEN. Otherwise it reads a file that
only its owner can read: PENUMBRA_TOKEN_FILE, or ~/.config/penumbra/token.
The program refuses a file that grants its group or others any access, as
umbra refuses such a cluster token file. A client sends the token as a
bearer token, ``Authorization: Bearer <token>``. The engine compares it in
constant time.
"""

import hmac
import os
import pathlib
import stat

ENVIRONMENT = "PENUMBRA_TOKEN"
FILE_ENVIRONMENT = "PENUMBRA_TOKEN_FILE"
DEFAULT_FILE = pathlib.Path("~/.config/penumbra/token")


class TokenError(Exception):
    """The farm token cannot be read, or is refused."""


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
        The file's first line, stripped.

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
        path: The token file, which wins over the environment. None takes
            PENUMBRA_TOKEN, or else the file of default_file.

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

    The time the comparison takes does not depend on where the tokens
    differ.
    """
    return hmac.compare_digest(given.encode(), token.encode())


def header(token: str) -> dict[str, str]:
    """Returns the HTTP header that carries a token."""
    return {"Authorization": f"Bearer {token}"}
