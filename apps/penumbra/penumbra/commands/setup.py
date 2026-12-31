# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra setup`` sets up the engine of a farm, on the engine's machine.

The problem. The engine needs the farm token, a podman secret of it, a
configuration, ``engine.toml``, and a container that starts at boot. Each is
easy to get wrong by hand, and a mistake shows only when the engine refuses
to start, or when a host takes no work.

The solution. The command runs on the engine's machine, as the user whose
podman runs the engine. It asks what the farm needs, one question at a time,
with the default shown:

1. **the farm's mounts**, each a directory of this machine;
2. **the umbra image** of the farm, by default that of penumbra's release;
3. **the database**: SQLite in the engine's volume, or the URL of a
   PostgreSQL or MariaDB server. A server has to answer with the URL's user
   before the command goes on. A URL without a password makes the command
   ask for it, without showing what is typed;
4. **the address and the port** that the engine listens on;
5. **the address by which hosts and users reach the engine**, for
   ``penumbra host add`` and PENUMBRA_ENGINE.

With ``--advanced`` it asks the times too (penumbra.config). Each question has
an option, such as ``--mounts``, and ``--yes`` takes the defaults of the rest.
So a script runs the command without a terminal.

The configuration is checked by the engine's own code (penumbra.config)
before anything changes. Then the steps run, one line each:

1. **token file.** The farm token, in ``~/.config/penumbra/token``, which
   only its owner reads. The command makes it when there is none.
2. **configuration.** ``~/.config/penumbra/engine.toml``, which only its owner
   reads, since a database's URL may hold a password.
3. **podman.** podman is of version 4.6 or later.
4. **farm token** and **config.** The podman secrets ``penumbra-token`` and
   ``penumbra-config``, of the token and of the configuration. A secret
   reaches the container without a file that others could read.
5. **lingering**, so that systemd starts the engine at boot.
6. **image.** The penumbra image of this version.
7. **unit.** The Quadlet unit ``~/.config/containers/systemd/
   penumbra-engine.container``, which runs the engine as a service of
   systemd (penumbra.commands.quadlet).
8. **engine.** systemd starts the engine, and the command waits until it
   answers. If that takes longer than WAIT, it fails with the engine's log.

At the end, it prints what to do next: copy the token, add each host, and
the PENUMBRA_ENGINE line for the users.

A second run. The command reads the configuration that it wrote, shows it,
and asks whether to change it. The engine starts again only if a secret or
the unit changed, or if it does not run.
"""

import argparse
from collections.abc import Callable, Sequence
import dataclasses
import getpass
import json
import os
import pathlib
import re
import secrets
import shlex
import socket
import sys
import time
import tomllib

import sqlalchemy as sa

import penumbra
from penumbra import client as client_module
from penumbra import config as config_module
from penumbra import token as token_module
from penumbra.commands import common
from penumbra.commands import host_add
from penumbra.commands import quadlet
from penumbra.engine import database

# The engine's configuration that the command writes.
DEFAULT_CONFIG = pathlib.Path("~/.config/penumbra/engine.toml")
# The unit, its service and its container.
UNIT = "penumbra-engine.container"
SERVICE = "penumbra-engine.service"
CONTAINER = "penumbra-engine"
# The podman secrets of the farm token and of the configuration.
TOKEN_SECRET = "penumbra-token"
CONFIG_SECRET = "penumbra-config"
# Where the engine reads its configuration in its container.
CONFIG_TARGET = "/etc/penumbra/engine.toml"
# The podman volume of the engine's data.
VOLUME = "penumbra"
# The umbra image of a new farm.
UMBRA_IMAGE = f"ghcr.io/sergioffpc/umbra:{penumbra.__version__}"
# The environment variable of a database's password, for a script.
PASSWORD_ENVIRONMENT = "PENUMBRA_DATABASE_PASSWORD"
# How long systemd waits before it starts the engine again, in seconds.
RESTART = 10
# How long the command waits for the engine to answer, and how often it asks,
# in seconds. The first start may download the engine's image.
WAIT = 120.0
POLL = 2.0
# The line of the configuration that holds the engine's public address.
ADDRESS_LINE = "# Hosts and users reach the engine at {}"
ADDRESS_PATTERN = re.compile(r"^# Hosts and users reach the engine at (\S+)$")
# The times that --advanced asks, and the type of each.
TIMES = {
    key: config_module.EngineConfig.model_fields[key].annotation
    for key in (
        "grace",
        "heartbeat",
        "fence",
        "loss",
        "retries",
        "quarantine",
        "retention",
    )
}


class Prompt:
    """Asks the user questions on the terminal. The tests give a fake one."""

    def is_terminal(self) -> bool:
        """Returns whether a user can answer: stdin is a terminal."""
        return sys.stdin.isatty()

    def ask(self, question: str, default: str) -> str:
        """Asks a question, and returns the answer, or the default."""
        shown = f" [{default}]" if default else ""
        return input(f"{question}{shown}: ").strip() or default

    def ask_password(self, question: str) -> str:
        """Asks for a password, without showing what the user types."""
        return getpass.getpass(f"{question}: ")


@dataclasses.dataclass
class Answers:
    """What the questions decide. The module lists them."""

    mounts: tuple[str, ...] = ()
    image: str = UMBRA_IMAGE
    # The database's URL. Empty is SQLite in the engine's volume.
    database: str = ""
    listen: str = config_module.EngineConfig().listen
    # The address by which hosts and users reach the engine. Empty is the
    # default of the listen address.
    address: str = ""
    # The other keys of the configuration, such as the times.
    rest: dict = dataclasses.field(default_factory=dict)


def add_parser(commands: argparse._SubParsersAction) -> None:
    """Adds ``setup`` to penumbra's commands."""
    parser = commands.add_parser(
        "setup",
        help="set up the farm's engine on this machine",
        description="Sets up penumbra's engine on this machine: the farm"
        " token, engine.toml, the podman secrets and a Quadlet unit, and"
        " starts the engine. Run again, it changes only what is asked.",
    )
    parser.add_argument(
        "--mounts", help="the farm's mounts, separated by commas"
    )
    parser.add_argument("--image", help="the farm's umbra image")
    parser.add_argument(
        "--database",
        help="sqlite, or the URL of a PostgreSQL or MariaDB server; its"
        f" password may come from ${PASSWORD_ENVIRONMENT}",
    )
    parser.add_argument(
        "--listen", help="the address and the port the engine listens on"
    )
    parser.add_argument(
        "--address",
        help="the URL by which hosts and users reach the engine",
    )
    parser.add_argument(
        "--advanced", action="store_true", help="ask the times too"
    )
    for key, kind in TIMES.items():
        parser.add_argument(f"--{key}", type=kind, help=f"the key {key}")
    parser.add_argument(
        "--yes",
        action="store_true",
        help="take the defaults of what no option gives, without a terminal",
    )
    parser.add_argument(
        "--config",
        type=pathlib.Path,
        help=f"the engine's configuration (default: {DEFAULT_CONFIG})",
    )
    parser.add_argument(
        "--token-file",
        type=pathlib.Path,
        help="the file of the farm token, made if missing (default: the file"
        " of $PENUMBRA_TOKEN_FILE or ~/.config/penumbra/token)",
    )
    parser.set_defaults(run=lambda arguments: common.run(run, arguments))


def run(arguments: argparse.Namespace) -> int:
    """Sets up the engine, as the module says."""
    prompt = getattr(arguments, "prompt", None) or Prompt()
    if not arguments.yes and not prompt.is_terminal():
        raise common.CommandError(
            common.EXIT_USAGE,
            "no terminal to ask on: give --yes, and the options of what is"
            " not the default",
        )
    config_file = (arguments.config or DEFAULT_CONFIG).expanduser()
    current = read_current(config_file)
    answers = decide(arguments, prompt, current)
    values = config_values(answers)
    text = config_text(values, answers.address)
    try:
        engine_config = config_module.validate(
            tomllib.loads(text), str(config_file)
        )
    except config_module.ConfigError as error:
        raise common.CommandError(common.EXIT_USAGE, str(error)) from error
    token_file = arguments.token_file or token_module.default_file()
    host = quadlet.Host(
        getattr(arguments, "shell", None) or quadlet.Local(), "engine"
    )
    farm_token = ensure_token(host, token_file.expanduser())
    if write_private(host, config_file, text) and current is not None:
        host.say(
            "the engine restarts: a restart that takes longer than fence"
            f" ({engine_config.fence:g} s) makes the agents stop their tasks"
        )
    install(host, engine_config, farm_token, text)
    engine = getattr(arguments, "client", None) or client_module.Client.connect(
        local_url(engine_config), farm_token
    )
    wait_for_engine(
        host,
        engine,
        getattr(arguments, "clock", time.monotonic),
        getattr(arguments, "sleep", time.sleep),
    )
    print_next_steps(host, token_file, answers.address)
    return common.EXIT_SUCCESS


@dataclasses.dataclass(frozen=True)
class Current:
    """The configuration that a former run wrote."""

    answers: Answers
    text: str


def read_current(path: pathlib.Path) -> Current | None:
    """Reads the configuration of a former run, if there is one.

    Raises:
        CommandError: The file cannot be read, or is refused.
    """
    if not path.exists():
        return None
    try:
        text = path.read_text(encoding="utf-8")
        engine_config = config_module.validate(tomllib.loads(text), str(path))
    except OSError as error:
        raise common.CommandError(
            common.EXIT_FAILURE, f"cannot read '{path}': {error.strerror}"
        ) from error
    except tomllib.TOMLDecodeError as error:
        raise common.CommandError(
            common.EXIT_USAGE, f"'{path}' is not TOML: {error}"
        ) from error
    except config_module.ConfigError as error:
        raise common.CommandError(common.EXIT_USAGE, str(error)) from error
    address = ""
    for line in text.splitlines():
        found = ADDRESS_PATTERN.match(line)
        if found:
            address = found.group(1)
    values = engine_config.model_dump(exclude_defaults=True)
    answers = Answers(
        mounts=tuple(values.pop("mounts", ())),
        image=values.pop("image", ""),
        database=values.pop("database", ""),
        listen=values.pop("listen", engine_config.listen),
        address=address,
        rest=values,
    )
    return Current(answers, text)


def decide(
    arguments: argparse.Namespace, prompt: Prompt, current: Current | None
) -> Answers:
    """Returns the answers: the options, then the user's, then the defaults.

    Raises:
        CommandError: An answer is refused, without a user to ask again.
    """
    answers = current.answers if current else Answers()
    answers = dataclasses.replace(answers, rest=dict(answers.rest))
    if current is not None:
        print(f"The configuration of {CONTAINER}:")
        print(shown_config(answers))
    ask = not arguments.yes and (
        current is None
        or prompt.ask("Change it (y or n)", "n").lower().startswith("y")
    )
    questions = Questions(prompt, ask)
    answers.mounts = questions.mounts(arguments.mounts, answers.mounts)
    answers.image = questions.text(
        "The farm's umbra image", arguments.image, answers.image or UMBRA_IMAGE
    )
    answers.database = questions.database(
        arguments.database,
        answers.database,
        answers.rest.get("data", config_module.DEFAULT_DATA),
    )
    answers.listen = questions.listen(arguments.listen, answers.listen)
    answers.address = questions.address(
        arguments.address, answers.address or default_address(answers.listen)
    )
    for key, kind in TIMES.items():
        given = getattr(arguments, key)
        if given is not None:
            answers.rest[key] = given
        elif ask and arguments.advanced:
            default = answers.rest.get(
                key, config_module.EngineConfig.model_fields[key].default
            )
            answers.rest[key] = questions.number(key, kind, default)
    return answers


class Questions:
    """The questions, each with its option and its default.

    An option wins over the question. Without a user to ask, the default is
    the answer. A user whose answer is refused is asked again. Without one,
    the refusal ends the command.
    """

    def __init__(self, prompt: Prompt, ask: bool):
        """Asks on a prompt, or takes the defaults if ask is False."""
        self._prompt = prompt
        self._ask = ask

    def answer(
        self,
        question: str,
        given: str | None,
        default: str,
        check: Callable[[str], object],
    ):
        """Returns what check makes of the option, an answer or the default.

        Raises:
            CommandError: check refused the option or the default.
        """
        if given is not None or not self._ask:
            return check(default if given is None else given)
        while True:
            try:
                return check(self._prompt.ask(question, default))
            except common.CommandError as error:
                print(f"penumbra: {error.message}", file=sys.stderr)

    def text(self, question: str, given: str | None, default: str) -> str:
        """Returns a text that holds no space."""
        return self.answer(question, given, default, no_space)

    def mounts(
        self, given: str | None, default: Sequence[str]
    ) -> tuple[str, ...]:
        """Returns the farm's mounts, each a directory of this machine."""
        return self.answer(
            "The farm's mounts, separated by commas",
            given,
            ", ".join(default),
            mounts,
        )

    def database(self, given: str | None, default: str, data: str) -> str:
        """Returns the database's URL, with its password, once it is checked.

        Args:
            given: The option.
            default: The current URL.
            data: The engine's data directory (see check_database).
        """
        shown = database.shown(default) if default else "sqlite"
        return self.answer(
            "The database: sqlite, or the URL of a PostgreSQL or MariaDB"
            " server",
            given,
            shown,
            lambda answer: checked_database(
                with_password(
                    default if answer == shown and default else answer,
                    self._prompt,
                    self._ask,
                ),
                data,
            ),
        )

    def listen(self, given: str | None, default: str) -> str:
        """Returns the address and the port that the engine listens on."""
        return self.answer(
            "The address and the port the engine listens on",
            given,
            default,
            listen,
        )

    def address(self, given: str | None, default: str) -> str:
        """Returns the URL by which hosts and users reach the engine."""
        return self.answer(
            "The address by which hosts and users reach the engine",
            given,
            default,
            public_address,
        )

    def number(self, key: str, kind: type, default: float) -> float:
        """Returns a number of the configuration."""

        def check(answer: str) -> float:
            try:
                return kind(answer)
            except ValueError as error:
                raise common.CommandError(
                    common.EXIT_USAGE, f"{key}: '{answer}' is not a number"
                ) from error

        return self.answer(key, None, f"{default:g}", check)


def no_space(answer: str) -> str:
    """Returns an answer, unless it is empty or holds a space.

    Raises:
        CommandError: It is empty, or holds a space.
    """
    if not answer:
        raise common.CommandError(common.EXIT_USAGE, "the answer is empty")
    if any(character.isspace() for character in answer):
        raise common.CommandError(
            common.EXIT_USAGE, f"'{answer}' holds a space"
        )
    return answer


def mounts(answer: str) -> tuple[str, ...]:
    """Returns the mounts of an answer, separated by commas.

    Raises:
        CommandError: There is none, or one is not an absolute path to a
            directory of this machine, or holds a space.
    """
    found = tuple(part.strip() for part in answer.split(",") if part.strip())
    if not found:
        raise common.CommandError(
            common.EXIT_USAGE,
            "a farm needs a mount: penumbra refuses every scene outside them",
        )
    missing = [mount for mount in found if not os.path.isdir(mount)]
    if missing:
        raise common.CommandError(
            common.EXIT_USAGE,
            "this machine lacks the mounts "
            + ", ".join(f"'{mount}'" for mount in missing),
        )
    for mount in found:
        host_add.refuse_in_unit(mount)
        if not mount.startswith("/"):
            raise common.CommandError(
                common.EXIT_USAGE, f"the mount '{mount}' is not absolute"
            )
    return found


def listen(answer: str) -> str:
    """Returns a listen address, as ``0.0.0.0:8740``.

    Raises:
        CommandError: It names no port.
    """
    _, colon, port = answer.rpartition(":")
    if not colon or not port.isdigit() or not 0 < int(port) < 65536:
        raise common.CommandError(
            common.EXIT_USAGE,
            f"'{answer}' is not an address and a port, such as 0.0.0.0:8740",
        )
    return answer


def default_address(listen_address: str) -> str:
    """Returns the URL that reaches an engine on a listen address.

    An engine on every address is reached by this machine's name.
    """
    host, _, port = listen_address.rpartition(":")
    host = host.strip("[]")
    if host in ("", "0.0.0.0", "::"):
        host = socket.getfqdn()
    elif ":" in host:
        host = f"[{host}]"
    return f"http://{host}:{port}"


def public_address(answer: str) -> str:
    """Returns the URL by which hosts reach the engine.

    Raises:
        CommandError: It names this machine as localhost, or holds a space.
    """
    no_space(answer)
    host_add.refuse_loopback(answer)
    host_add.refuse_in_unit(answer)
    return answer


def with_password(url: str, prompt: Prompt, ask: bool) -> str:
    """Returns a database's URL, and the password that it lacks.

    ``sqlite`` stands for the default, the empty URL. The password of a
    server comes from PASSWORD_ENVIRONMENT, or from the user, unseen.

    Raises:
        CommandError: The URL cannot be read.
    """
    if url == "sqlite":
        return ""
    try:
        database.shown(url)
    except database.DatabaseError as error:
        raise common.CommandError(common.EXIT_USAGE, str(error)) from error
    parsed = sa.make_url(url)
    if parsed.get_backend_name() == "sqlite" or parsed.password is not None:
        return url
    password = os.environ.get(PASSWORD_ENVIRONMENT)
    if password is None and ask:
        password = prompt.ask_password(
            f"The password of {parsed.username} on {parsed.host} (not shown)"
        )
    if not password:
        return url
    return parsed.set(password=password).render_as_string(hide_password=False)


def checked_database(url: str, data: str) -> str:
    """Returns a database's URL, once check_database passed it."""
    check_database(url, data)
    return url


def check_database(url: str, data: str) -> None:
    """Checks that the engine can use a database.

    A server has to answer, with the URL's user and password. An SQLite
    file has to be in the engine's volume, at data, or it would not outlive
    its container. The file itself is in the volume, which this machine does
    not see.

    Raises:
        CommandError: The engine could not use it. The message never holds
            the password.
    """
    if not url:
        return
    try:
        database.shown(url)
    except database.DatabaseError as error:
        raise common.CommandError(common.EXIT_USAGE, str(error)) from error
    parsed = sa.make_url(url)
    if parsed.get_backend_name() == "sqlite":
        path = pathlib.PurePosixPath(parsed.database or "")
        if not path.is_relative_to(data) or path == pathlib.PurePath(data):
            raise common.CommandError(
                common.EXIT_USAGE,
                f"the SQLite file '{path}' is outside the engine's volume,"
                f" {data}, and would not outlive its container",
            )
        return
    try:
        engine = database.connect(url)
        try:
            database.check(engine)
        finally:
            engine.dispose()
    except database.DatabaseError as error:
        raise common.CommandError(common.EXIT_FAILURE, str(error)) from error


def config_values(answers: Answers) -> dict:
    """Returns the keys of the configuration that the answers make."""
    values = {
        "image": answers.image,
        "mounts": list(answers.mounts),
        "listen": answers.listen,
    }
    if answers.database:
        values["database"] = answers.database
    return {**values, **answers.rest}


def toml_value(value: object) -> str:
    """Returns a value of the configuration as TOML writes it."""
    if isinstance(value, (list, tuple)):
        return "[" + ", ".join(toml_value(item) for item in value) + "]"
    if isinstance(value, float) and value.is_integer():
        return str(int(value))
    if isinstance(value, (int, float)):
        return repr(value)
    # A string of JSON is a basic string of TOML.
    return json.dumps(value, ensure_ascii=False)


def config_text(values: dict, address: str) -> str:
    """Returns the text of engine.toml, which names the engine's address."""
    lines = [
        "# penumbra's engine, written by penumbra setup.",
        ADDRESS_LINE.format(address),
        *(f"{key} = {toml_value(value)}" for key, value in values.items()),
    ]
    return "\n".join(lines) + "\n"


def shown_config(answers: Answers) -> str:
    """Returns the answers as the command shows them, without a password."""
    rows = [
        ("mounts", ", ".join(answers.mounts) or "none"),
        ("image", answers.image),
        (
            "database",
            database.shown(answers.database) if answers.database else "sqlite",
        ),
        ("listen", answers.listen),
        ("address", answers.address or "-"),
        *(
            (key, f"{value:g}" if isinstance(value, float) else value)
            for key, value in answers.rest.items()
        ),
    ]
    return "\n".join(f"  {key}: {value}" for key, value in rows)


def ensure_token(host: quadlet.Host, path: pathlib.Path) -> str:
    """Returns the farm token of a file, which it makes if there is none.

    Raises:
        CommandError: The file cannot be made, or is refused.
    """
    made = False
    if not path.exists():
        try:
            path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
            descriptor = os.open(
                path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600
            )
            with os.fdopen(descriptor, "w", encoding="utf-8") as file:
                file.write(secrets.token_hex(32) + "\n")
        except OSError as error:
            raise common.CommandError(
                common.EXIT_FAILURE, f"cannot make '{path}': {error.strerror}"
            ) from error
        made = True
    try:
        farm_token = token_module.read_file(path)
    except token_module.TokenError as error:
        raise common.CommandError(common.EXIT_USAGE, str(error)) from error
    quadlet.report(host, "token file", f"{path} {"made" if made else "kept"}")
    return farm_token


def write_private(host: quadlet.Host, path: pathlib.Path, text: str) -> bool:
    """Writes a file that only its owner reads, unless it holds the text.

    The text goes into a file of another name, which then takes the file's
    place. So the file is never half written. A file that holds the text
    becomes its owner's alone too.

    Returns:
        Whether the file changed.

    Raises:
        CommandError: The file cannot be written.
    """
    try:
        if path.exists() and path.read_text(encoding="utf-8") == text:
            path.chmod(0o600)
            quadlet.report(host, "configuration", f"{path} unchanged")
            return False
        path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        new = path.with_name(f".{path.name}.new")
        new.unlink(missing_ok=True)
        descriptor = os.open(new, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(descriptor, "w", encoding="utf-8") as file:
            file.write(text)
        new.replace(path)
    except OSError as error:
        raise common.CommandError(
            common.EXIT_FAILURE, f"cannot write '{path}': {error.strerror}"
        ) from error
    quadlet.report(host, "configuration", f"{path} written")
    return True


def install(
    host: quadlet.Host,
    engine_config: config_module.EngineConfig,
    farm_token: str,
    text: str,
) -> None:
    """Runs the steps of podman and systemd, and starts the engine."""
    check_podman(host)
    changed = quadlet.make_secret(
        host, "farm token", TOKEN_SECRET, farm_token, SERVICE
    )
    changed |= quadlet.make_secret(host, "config", CONFIG_SECRET, text, SERVICE)
    quadlet.enable_lingering(host, "the user", "penumbra setup")
    pull_image(host, penumbra.image())
    written = quadlet.write_unit(
        host, UNIT, unit(penumbra.image(), engine_config.data)
    )
    quadlet.start(
        host,
        "engine",
        SERVICE,
        reload=written is not None,
        restart=changed or written is not None,
    )


def check_podman(host: quadlet.Host) -> None:
    """Checks that podman is there, and of a version that Quadlet serves.

    Raises:
        CommandError: podman is missing or too old.
    """
    stdout = quadlet.run_step(
        host,
        "podman",
        """command -v podman >/dev/null || { echo missing; exit 0; }
podman version --format '{{.Client.Version}}'
""",
    )
    version = stdout.strip()
    if version == "missing":
        quadlet.fail(host, "podman is not installed")
    if quadlet.version_tuple(version) < quadlet.OLDEST_PODMAN:
        oldest = ".".join(str(part) for part in quadlet.OLDEST_PODMAN)
        quadlet.fail(
            host, f"podman {version} is too old: the engine needs {oldest}"
        )
    quadlet.report(host, "podman", version)


def pull_image(host: quadlet.Host, image: str) -> None:
    """Downloads the engine's image, unless podman has it."""
    stdout = quadlet.run_step(
        host,
        "image",
        f"""image={shlex.quote(image)}
if podman image exists "$image"; then echo unchanged; exit 0; fi
podman pull -q "$image" >/dev/null
echo changed
""",
    )
    quadlet.report(
        host,
        "image",
        f"{image} {"pulled" if quadlet.outcome(stdout) else "unchanged"}",
    )


def unit(image: str, data: str) -> str:
    """Returns the text of the engine's Quadlet unit.

    The unit runs the engine with the options that the manual gives
    ``podman run`` (apps/penumbra/README.md, "Starting the engine by hand"),
    but on the machine's network. So the engine listens at the configuration's
    address itself, and reaches a database of this machine at localhost:

    - the volume of its data;
    - the farm token, from its secret, as a variable;
    - the configuration, from its secret, as the file that the engine reads.

    systemd starts the engine again RESTART seconds after it ends, as often
    as it ends, and at boot.

    Args:
        image: The penumbra image.
        data: The directory of the engine's data, in its container.
    """
    lines = [
        "# penumbra's engine, written by penumbra setup.",
        "[Unit]",
        "Description=penumbra's engine",
        "StartLimitIntervalSec=0",
        "Wants=network-online.target",
        "After=network-online.target",
        "",
        "[Container]",
        f"ContainerName={CONTAINER}",
        f"Image={quadlet.escape(image)}",
        "Network=host",
        f"Volume={VOLUME}:{quadlet.escape(data)}",
        f"Secret={TOKEN_SECRET},type=env,target=PENUMBRA_TOKEN",
        f"Secret={CONFIG_SECRET},type=mount,target={CONFIG_TARGET}",
        "Exec=engine",
        "",
        "[Service]",
        "Restart=always",
        f"RestartSec={RESTART}",
        "",
        "[Install]",
        "WantedBy=default.target",
    ]
    return "\n".join(lines) + "\n"


def local_url(engine_config: config_module.EngineConfig) -> str:
    """Returns the URL by which this machine reaches the engine."""
    host, port = engine_config.address()
    if host == "0.0.0.0":
        host = "127.0.0.1"
    elif host == "::":
        host = "[::1]"
    elif ":" in host:
        host = f"[{host}]"
    return f"http://{host}:{port}"


def wait_for_engine(
    host: quadlet.Host,
    engine: client_module.Client,
    clock: Callable[[], float],
    sleep: Callable[[float], None],
) -> None:
    """Waits until the engine answers, of this version.

    Raises:
        CommandError: It does not within WAIT. The message holds the
            engine's last lines of log.
    """
    deadline = clock() + WAIT
    while True:
        try:
            if engine.farm().version == penumbra.__version__:
                quadlet.report(host, "engine", "answers")
                return
        except client_module.ClientError:
            pass
        if clock() >= deadline:
            break
        sleep(POLL)
    log = quadlet.log(host, SERVICE)
    quadlet.fail(
        host,
        f"the engine does not answer after {WAIT:g} s. Its log:\n"
        f"{log.rstrip()}",
    )


def print_next_steps(
    host: quadlet.Host, token_file: pathlib.Path, address: str
) -> None:
    """Prints what to do next, to give the farm its hosts and users."""
    host.say(f"""
The engine runs. Next:
1. Copy the farm token to each machine that submits jobs or adds hosts,
   readable by its owner alone (chmod 600):
   {token_file}
2. Add each host from such a machine:
   penumbra host add <user>@<host> --engine={address}
3. Have the users set:
   export PENUMBRA_ENGINE={address}""")
