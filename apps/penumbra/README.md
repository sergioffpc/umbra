# penumbra

penumbra renders an animation on many machines at once. An animation is a
long row of images, its **frames**, and each may take umbra an hour or more.
penumbra shares the frames out among the machines of a **render farm**, so
that many render at the same time. No frame is ready sooner than on one
machine, but the whole animation is.

This manual explains how to set up a farm and render on it.
[umbra's manual](../umbra/README.md) explains umbra itself, the renderer that
penumbra runs.

## How it works

These words name the parts of a farm:

- A **job** is what you submit: a scene, and which of its frames to render.
- A **task** is a few consecutive frames of a job. penumbra splits each job
  into tasks. Each task is one run of `umbra render --frames=a..b`, which
  writes into a directory of its own, its **run directory**.
- A **host** is a machine that renders. It runs one task at a time.
- The **kind of device** of a job is CPU or GPU. All its tasks render on that
  kind.
- The **engine** is the one program that holds the farm's queue. The oldest
  job goes first, and its tasks go in the order of their frames. A host with
  a GPU renders the GPU jobs before the CPU jobs.
- An **agent** is the program on each host that asks the engine for tasks and
  runs them.
- An **invocation** is one time that a host runs a task. A task that is
  interrupted and goes on later has several.
- A **denoise job** takes the noise out of the frames that a render job left,
  with `umbra denoise`. It has one task, and may **follow** the render job:
  it then waits until that job completed.
- An **encode job** makes the movies of the frames, with `umbra encode`. It
  has one task, and may follow the denoise job, or the render job, in the same
  way.

```text
your machine             the engine's machine      each host
┌──────────────────┐     ┌──────────────────┐      ┌────────────────┐
│ penumbra render  │     │ penumbra engine  │      │ penumbra agent │
│ penumbra status  │────▶│ the queue        │◀─────│ umbra render   │
│ ...              │     │ and the history  │      │                │
└──────────────────┘     └──────────────────┘      └────────────────┘
        └──── the shared disks, at the same paths everywhere ────┘
```

An arrow goes from the program that calls to the one that answers.

The hosts run umbra in **containers**. A container is a program that runs
with files of its own, apart from the rest of the machine. Those files come
from an **image**, a package that holds the program and everything it needs.
So umbra need not be installed on any host. **podman** is the tool that
downloads images and runs containers.

penumbra is released with umbra, and has umbra's version. The engine and the
agents are one image, `ghcr.io/sergioffpc/penumbra:X.Y.Z`. The command line,
`penumbra`, is a Python package, a wheel among the files of umbra's GitHub
Release. In this manual, `X.Y.Z` stands for the version.

## Contents

- [How it works](#how-it-works)
- [What a farm needs](#what-a-farm-needs)
- [Making the farm token](#making-the-farm-token)
- [Starting the engine](#starting-the-engine)
- [Starting the engine by hand](#starting-the-engine-by-hand)
- [Choosing the database](#choosing-the-database)
- [Upgrading the farm](#upgrading-the-farm)
- [Adding a host](#adding-a-host)
- [Syncing the hosts](#syncing-the-hosts)
- [Starting an agent by hand](#starting-an-agent-by-hand)
- [What an agent does on its host](#what-an-agent-does-on-its-host)
- [Installing the command line](#installing-the-command-line)
- [Rendering a job](#rendering-a-job)
- [What happens to a task](#what-happens-to-a-task)
- [Denoising a job](#denoising-a-job)
- [Encoding a job](#encoding-a-job)
- [Following a job](#following-a-job)
- [Stopping and resuming a job](#stopping-and-resuming-a-job)
- [Looking at the farm](#looking-at-the-farm)
- [Looking at a host](#looking-at-a-host)
- [Taking a host out](#taking-a-host-out)
- [Scripting the farm: the HTTP API](#scripting-the-farm-the-http-api)

## What a farm needs

- **Shared mounts.** The scenes and the rendered images are on shared disks,
  such as `/mnt/shots` and `/mnt/renders`. Every host, and every machine that
  submits jobs, has them at the same paths. penumbra refuses a scene or an
  output directory outside them. A host that lacks one of them takes no work.
- **A machine for the engine**, with podman. Every host and every user
  reaches one port of it, 8740. A podman volume, a directory that outlives
  the container, holds the engine's database, unless a server does, and what
  umbra prints on the hosts.
- **Hosts**, with Linux and podman. Each has a user of its own for the farm,
  and that user's podman runs the agent and the tasks. This podman is
  rootless: it runs without the rights of an administrator. A host with GPUs
  also needs the NVIDIA driver, and a file that tells podman how to give the
  GPUs to a container:
  `sudo nvidia-ctk cdi generate --output=/etc/cdi/nvidia.yaml`. A host
  without a GPU renders CPU jobs only.
- **A database**, for the queue. The default is a file of SQLite, which the
  engine makes in its volume. The engine can also use a database on a server
  of PostgreSQL or MariaDB (see [Choosing the database](#choosing-the-database)).
- **Machines that submit jobs**, with podman, and with Python 3.14 and pipx
  for the command line. podman is needed there because `penumbra render`
  checks each job with umbra before it queues it.
- **The farm token**, a secret that the engine, the agents and the users
  share. The engine refuses every call without it.

The engine speaks plain HTTP, which does not hide the token from someone who
can listen on the network. Keep the engine on the farm's own network, or put a
proxy with TLS in front of it.

## Making the farm token

`penumbra setup` makes the farm token on the engine's machine when there is
none (see [Starting the engine](#starting-the-engine)). To make it yourself,
make it once, with a random text that nobody can guess:

```sh
mkdir -p ~/.config/penumbra
(umask 077 && openssl rand -hex 32 >~/.config/penumbra/token)
```

`umask 077` makes a file that only you can read. Copy the file to the engine's
machine and to every machine that submits jobs, and keep it so: penumbra
refuses a token file that gives any access to others. `penumbra host add`
gives it to the hosts (see [Adding a host](#adding-a-host)).

The command line takes the token from the first of these that is there:

1. the file that `--token-file` names;
2. `PENUMBRA_TOKEN`, which holds the token itself;
3. the file that `PENUMBRA_TOKEN_FILE` names, or `~/.config/penumbra/token` if
   the variable is not set.

The engine and the agents run as containers, which do not see that file. Give
the token to podman as a secret, on the engine's machine, and on a host whose
agent you start by hand. The commands below hand the secret to the container:

```sh
podman secret create penumbra-token ~/.config/penumbra/token
```

## Starting the engine

On the engine's machine, install the command line (see [Installing the
command line](#installing-the-command-line)), and run, as the user whose
podman runs the engine:

```sh
penumbra setup
```

It asks what the farm needs, one question at a time, with the default in
brackets. Press Enter to take it:

1. **The farm's mounts**, separated by commas. Each has to be a directory of
   this machine.
2. **The umbra image** of the farm. The default is the image of the command
   line's own release, `ghcr.io/sergioffpc/umbra:X.Y.Z`.
3. **The database**: `sqlite`, the default, for a file in the engine's volume,
   or the URL of a PostgreSQL or MariaDB server (see [Choosing the
   database](#choosing-the-database)). Leave the password out of the URL: the
   command asks for it, and does not show what you type. It then checks that
   the server answers, with the URL's user and password.
4. **The address and the port** that the engine listens on, `0.0.0.0:8740` by
   default, which is every address of the machine.
5. **The address by which hosts and users reach the engine**, such as
   `http://engine.example:8740`. penumbra refuses `localhost`, since a host's
   agent calls the same address.

With `--advanced`, it asks the times too (see below). Then it checks the
configuration with the engine's own code, before anything changes, and does
these steps, one line each:

1. It makes the farm token, `~/.config/penumbra/token`, if there is none.
2. It writes the configuration, `~/.config/penumbra/engine.toml`, which only
   you can read.
3. It checks that podman is of version 4.6 or later.
4. It makes the podman secrets `penumbra-token`, of the token, and
   `penumbra-config`, of the configuration, which may hold the database's
   password.
5. It enables lingering for the user, so that the engine starts at boot. If
   the user may not, the command says so, with the command to run:
   `sudo loginctl enable-linger <user>`.
6. It downloads the penumbra image of its own version.
7. It writes the engine's unit,
   `~/.config/containers/systemd/penumbra-engine.container`. systemd starts
   the engine from it, again after the engine ends, and at boot. The engine
   runs on the machine's network, so it listens at the address of step 4 of
   the questions itself, and reaches a database server of the machine at
   `localhost`.
8. It starts the engine, and waits until it answers. If that takes longer
   than two minutes, it fails, and prints the engine's last lines of log.

At the end, it prints what to do next: copy the token to each machine that
submits jobs or adds hosts, run `penumbra host add` for each host, and the
`PENUMBRA_ENGINE` line for the users.

Run the command again whenever you like. It shows the configuration, and asks
whether to change it. It starts the engine again only if a secret or the unit
changed. While the engine restarts, the agents cannot reach it. An agent that
cannot reach the engine for F seconds stops its task (see below), so a
restart that takes longer than that sends the running tasks back into the
queue.

Each question has an option: `--mounts`, `--image`, `--database`, `--listen`
and `--address`, and `--grace`, `--heartbeat`, `--fence`, `--loss`,
`--retries`, `--quarantine` and `--retention` for the times. `--yes` takes
the defaults, or the current values, of the rest, and asks nothing. So a
script runs the command without a terminal. The script gives the database's
password in `PENUMBRA_DATABASE_PASSWORD`, rather than in the URL, where
other users of the machine could read it on the command line:

```sh
PENUMBRA_DATABASE_PASSWORD=… penumbra setup --yes \
  --mounts=/mnt/renders,/mnt/shots \
  --database=postgresql+psycopg://penumbra@db.example/penumbra \
  --address=http://engine.example:8740
```

systemd runs the engine as the service `penumbra-engine` of the user:

```sh
systemctl --user status penumbra-engine    # whether it runs
journalctl --user -u penumbra-engine       # what it printed
```

An engine that you started by hand, as below, has the container's name that
the unit uses. Remove it first, with `podman rm -f penumbra-engine`. The
volume `penumbra` keeps the queue.

**The times.** Each agent sends the engine a **heartbeat** every H seconds, a
small message that says that its host is alive. If a host falls silent, the
engine gives its task to another one. But the first host may only have lost
the network, and still be rendering. Two hosts would then write into one run
directory. So an agent that gets no answer from the engine for F seconds stops
its own task, and the engine waits longer than that, L seconds, before it
gives the task away. The engine refuses a configuration unless:

- L is longer than F, H and the grace period together. With the defaults,
  that is 420 s against 60 + 10 + 300 = 370 s;
- F is longer than H, so that one lost heartbeat does not stop a task.

An agent also sends heartbeats while it downloads an image. So a download may
take longer than L, and the host keeps its task. The download itself has no
time limit. If one hangs, stop the task with `penumbra stop`.

## Starting the engine by hand

`penumbra setup` does these steps. To do them yourself, first make the farm
token and its podman secret (see [Making the farm token](#making-the-farm-token)).
Then write the engine's configuration, `engine.toml`. Every key has a
default, but a farm needs at least its `image` and its `mounts`. Without
mounts, penumbra refuses every scene. The keys that start with `#` show their
defaults:

```toml
image = "ghcr.io/sergioffpc/umbra:X.Y.Z"   # the farm's current umbra image
mounts = ["/mnt/renders", "/mnt/shots"]    # the farm's shared mounts
# database = "sqlite:////var/lib/penumbra/penumbra.db"   # the queue and hosts
# data = "/var/lib/penumbra"   # the directory of what umbra prints
# listen = "0.0.0.0:8740"      # the address and the port
# grace = 300        # seconds from SIGTERM to SIGKILL of a stopped task
# heartbeat = 10     # H: seconds between two heartbeats of an agent
# fence = 60         # F: an agent cut off this long stops its task
# loss = 420         # L: a host silent this long loses its task
# retries = 2        # retries of a task that failed with 1 or a signal
# quarantine = 3     # K: faults of a host in a row that take it out
# retention = 604800 # seconds a finished job is kept: 7 days
```

Then start the engine:

```sh
podman run -d --name penumbra-engine --restart=always -p 8740:8740 \
  -v penumbra:/var/lib/penumbra \
  -v "$PWD/engine.toml:/etc/penumbra/engine.toml:ro" \
  --secret penumbra-token,type=env,target=PENUMBRA_TOKEN \
  ghcr.io/sergioffpc/penumbra:X.Y.Z engine
```

The queue is in the volume `penumbra`, in a file of SQLite. So a new engine
started with the same volume goes on where the last one stopped.

## Choosing the database

The engine keeps the queue, the hosts and the history in a database. `database`
in `engine.toml` says which one, as a URL. There are three kinds:

| Database | Example of `database` |
| --- | --- |
| SQLite, the default | `sqlite:////var/lib/penumbra/penumbra.db` |
| PostgreSQL | `postgresql+psycopg://penumbra:PASSWORD@db.example:5432/penumbra` |
| MariaDB | `mariadb+pymysql://penumbra:PASSWORD@db.example:3306/penumbra` |

**SQLite** is a database in one file. It needs no server and no setup, and a
small farm needs nothing else. The path in the URL has four slashes: three
belong to the URL, and the fourth starts the path. Keep the file on a disk of
the engine's machine, not on a network share, where SQLite cannot lock it
reliably.

**PostgreSQL and MariaDB** are servers. Choose one if you already run it, and
want its backups to cover the farm. The penumbra image holds what the engine
needs to talk to either. The nightly tests run on PostgreSQL 18 and MariaDB
11.8. Before you start the engine:

1. Make a database and a user for penumbra alone. The engine makes its tables
   there, and changes them when you upgrade, so the user has to have the right
   to do that. In PostgreSQL:

   ```sql
   CREATE USER penumbra PASSWORD 'PASSWORD';
   CREATE DATABASE penumbra OWNER penumbra ENCODING 'UTF8' TEMPLATE template0;
   ```

   In MariaDB:

   ```sql
   CREATE DATABASE penumbra;
   CREATE USER penumbra IDENTIFIED BY 'PASSWORD';
   GRANT ALL ON penumbra.* TO penumbra;
   ```

2. Give `penumbra setup` the URL without its password, and the password when
   it asks. It does the rest of these steps. By hand, write the URL into
   `engine.toml`. The password goes between the `:` and the
   `@`. In a URL, some characters mean something else. Write them by their
   code in the password: `%40` for `@`, `%2F` for `/`, `%3A` for `:`, `%25` for
   `%`.
3. `engine.toml` now holds a password. Let only yourself read it with
   `chmod 600 engine.toml`, and give it to podman as a secret:

   ```sh
   podman secret create penumbra-config engine.toml
   ```

   In the command that starts the engine, put this line in place of the `-v`
   line of `engine.toml`:

   ```sh
     --secret penumbra-config,target=/etc/penumbra/engine.toml \
   ```

   After a change of the file, make the secret again with `--replace`, and the
   container too.

Options of the driver go at the end of the URL, after a `?`. For example, to
check the certificate of a PostgreSQL server, add
`?sslmode=verify-full&sslrootcert=/etc/penumbra/ca.pem`. For MariaDB, that is
`?ssl_ca=/etc/penumbra/ca.pem`. Mount the certificate into the container.

If the engine cannot reach the database as it starts, it says so and ends with
exit status 1. The message names the server, and never the password. With
`--restart=always`, podman then starts it again until the server answers. If the
server restarts later, the engine goes on once it answers again.

Volume or server, the directory `data` always holds what umbra prints. Keep
the volume in both cases.

penumbra does not move a farm from one database to another. Let the queue run
empty, then start the engine on the other database.

PostgreSQL's driver, psycopg, is under the LGPL 3. You may replace it with a
build of your own, in `/opt/penumbra/lib/python3.14/site-packages/`. The license
texts, and where its source is, are in
`/opt/penumbra/share/licenses/psycopg-binary/`.

## Upgrading the farm

All parts of penumbra, and the umbra image that a job uses, have to be of one
release:

- the engine refuses an agent of another version, and names both versions;
- `penumbra render` refuses an umbra image that is not of its own version and
  commit.

So an upgrade changes them together: `image` in `engine.toml` and the image of
the engine, and the command line on each machine that submits jobs. As it
starts, the engine brings its database up to date.

The agents follow the engine by themselves. An agent that `penumbra host add`
installed finds that the engine refuses its version. It then stops its task, as
`penumbra stop` does, downloads the penumbra image of the engine's version, and
starts again from it. The task goes back into the queue with the umbra image of
its job, and resumes on the next free host. So once the grace period has
passed after the engine's restart, every host runs the engine's version. An
agent never moves to another version than the engine's, an older one included.
An agent that cannot reach the engine stays as it is. An agent that you started
by hand ends, and you start it again with the engine's version.

The version alone needs nothing on the hosts. When the upgrade also changes
what an agent's unit holds, as a mount of `engine.toml` or the engine's
address, run `penumbra host sync` once the engine runs again (see [Syncing the
hosts](#syncing-the-hosts)).

Jobs that are in the queue go on with the image that they were submitted
with. The new `image` is for the jobs submitted after the restart. If you
render an older job again to resume it, penumbra submits it with the new
image. umbra does not resume a checkpoint of another build: it refuses, and
the task fails with exit status 2. So let the jobs that you want to resume
finish before you upgrade.

## Adding a host

From your machine, with the command line installed (see [Installing the
command line](#installing-the-command-line)), run:

```sh
penumbra host add farm@render07 --engine=http://engine.example:8740
```

`farm@render07` is what you would give `ssh`: the farm's user on the host,
and the host. penumbra runs your `ssh`, so it uses your keys and your
`~/.ssh/config`, and stores no key itself. The host's agent calls the engine
at the address of `--engine`, so give the address by which the host reaches
the engine. penumbra refuses `localhost`.

The command asks the engine for its version and the farm's mounts, and then
does these steps on the host, one line each:

1. It checks that podman is rootless, and of version 4.6 or later.
2. It checks that each mount of `engine.toml` is a directory on the host, and
   names those that are missing.
3. It makes the podman secret `penumbra-token` of the farm token. The token
   goes over the SSH connection, and never on a command line or on the screen.
4. It enables `podman.socket`, podman's service, through which the agent runs
   containers.
5. It enables lingering for the user, so that the agent starts at boot, before
   anyone logs in, and goes on after a logout. If the user may not, the command
   says so, with the command to run: `sudo loginctl enable-linger <user>`.
6. It downloads the penumbra image of the engine's version, and names it
   `localhost/penumbra-agent:current`.
7. It writes the agent's unit, `~/.config/containers/systemd/penumbra-agent.container`.
   systemd starts the agent from it, again after the agent ends, and at boot.
   The unit gives the agent the host's GPUs only if `/etc/cdi/nvidia.yaml`
   exists (see [What a farm needs](#what-a-farm-needs)).
8. It starts the agent, and waits until the engine lists the host. If that
   takes longer than two minutes, it fails, and prints the agent's last lines
   of log.

```text
farm@render07: podman: 5.4.2, rootless, with GPUs
farm@render07: mounts: /mnt/renders, /mnt/shots
farm@render07: farm token: the secret penumbra-token made
farm@render07: podman.socket: enabled
farm@render07: lingering: enabled
farm@render07: image: localhost/penumbra-agent:current is ghcr.io/sergioffpc/penumbra:X.Y.Z
farm@render07: unit: ~/.config/containers/systemd/penumbra-agent.container written, with the GPUs
farm@render07: agent: started
farm@render07: engine: render07 is in the farm
```

Run the command again whenever you like: it changes only what differs, and
the lines of the rest say `unchanged`. For example, after you add a GPU, or a
mount to `engine.toml`, it writes the unit again and restarts the agent. After
a new farm token, it makes the secret again. To do so on every host at once,
run `penumbra host sync` (see [Syncing the hosts](#syncing-the-hosts)).

At its end, the command records `farm@render07` with the engine, as the
destination of the host `render07`. The API gives it as the host's
`destination`.

On the host, systemd runs the agent as the service `penumbra-agent` of the
farm's user:

```sh
systemctl --user status penumbra-agent    # whether it runs
journalctl --user -u penumbra-agent       # what it printed
systemctl --user stop penumbra-agent      # stop it, with the grace period
```

## Syncing the hosts

An agent's unit holds what `penumbra host add` took from the engine's
configuration: the engine's address and the farm's mounts. The host holds the
farm token as a podman secret. It gives the GPUs only to a host that has
`/etc/cdi/nvidia.yaml`. After you change one of these, bring every host to the
engine's configuration from your machine:

```sh
penumbra host sync --engine=http://engine.example:8740
```

The command asks the engine for its hosts, and runs the steps of `penumbra
host add` again on each, through your `ssh`, at the destination that `host
add` recorded. It takes the farm token and `--engine` as `host add` does. A
host changes only where it differs. One line per host says what the command
did:

```text
render01: same
render02: changed: unit (+Volume=/mnt/textures:/mnt/textures), agent
render03: failed: cannot reach farm@render03 over ssh: ssh: connect to host render03 port 22: No route to host
render04: skipped: its agent was started by hand: run 'penumbra host add <destination>' once
```

- `same`: the host has the engine's configuration, and its agent goes on.
- `changed:` names the steps of `host add` that changed the host. After
  `unit` come the lines that the unit adds, after `+`, and those it drops,
  after `-`. `agent` means that the agent started again.
- `failed:` says why, and the command goes on to the next host.
- `skipped:` is a host whose agent was started by hand, or a name of `--host`
  that the engine does not list. Run `penumbra host add` once on such a host.

The command exits with 0 when every host is `same` or `changed`, and with 1
otherwise.

An agent that starts again stops its task first, with the grace period, as
`systemctl --user stop penumbra-agent` does (see [What an agent does on its
host](#what-an-agent-does-on-its-host)). The task goes back into the queue,
and resumes on the next free host. So the command syncs one host at a time,
and the rest of the farm goes on rendering.

| Option | What it does |
| --- | --- |
| `--dry-run` | Says, for each host, what would change, after `would change:`, and changes nothing. |
| `--host NAME` | Syncs only the host of that name. Give it again for more. |
| `--parallel N` | Syncs N hosts at once. Each of them may stop its task at the same time. |

## Starting an agent by hand

Start the agent by hand on a host that your machine cannot reach over SSH, or
whose podman is older than 4.6. Such an agent does not follow the engine's
version: start it again with the engine's version after each upgrade.

First make the secret of the farm token on the host (see [Making the farm
token](#making-the-farm-token)). Then log in on the host as the farm's user.
The first command keeps the user's services running at boot and after a
logout, which is called lingering. The second starts podman's service, through
which the agent runs containers. The third makes podman start the user's
containers again at boot. The last starts the agent:

```sh
loginctl enable-linger "$USER"
systemctl --user enable --now podman.socket
systemctl --user enable podman-restart.service
podman run -d --name penumbra-agent --restart=always --network=host \
  --user=0:0 --hostname="$(hostname)" \
  -v "$XDG_RUNTIME_DIR/podman/podman.sock:/run/podman/podman.sock" \
  -v /mnt/renders:/mnt/renders -v /mnt/shots:/mnt/shots \
  --device nvidia.com/gpu=all \
  --secret penumbra-token,type=env,target=PENUMBRA_TOKEN \
  ghcr.io/sergioffpc/penumbra:X.Y.Z \
  agent --engine=http://engine.example:8740 \
  --podman=unix:///run/podman/podman.sock
```

- `--hostname` gives the agent the host's name. The farm knows the host by it.
- The first `-v` gives the agent the socket of podman's service, the file
  through which the two talk. The containers of the tasks run beside the
  agent's, in the podman of the farm's user.
- The other `-v` options give the agent the farm's mounts. The agent takes no
  work if it does not see one, so name each mount of `engine.toml`.
- `--device` shows the agent the host's GPUs. The tasks of GPU jobs get them
  all, and those of CPU jobs get none. Leave the option out on a host without a
  GPU.
- `--user=0:0` runs the agent as root. With rootless podman, root inside a
  container is the farm's user outside it. The tasks run so too, and the files
  that they write belong to the farm's user.

The host joins the farm as its agent starts. `penumbra host` then shows it.

**After a reboot.** podman has no daemon that outlives a reboot, so
`--restart=always` alone does not start the agent again. At boot,
`podman-restart.service` starts each container of the user whose policy is
`always`, and the agent is one. It is a service of the user, and lingering
starts the user's services at boot, before anyone logs in. Without lingering,
the agent comes back only when the farm's user logs in, and stops when the user
logs out. podman 4 and podman 5 behave the same. If `loginctl` refuses
lingering to the farm's user, an administrator gives it with
`sudo loginctl enable-linger <user>`. To check, run
`loginctl show-user "$USER" --property=Linger`, which prints `Linger=yes`, and
after the next reboot `penumbra host` shows the host again.

To stop such an agent, give it the grace period:

```sh
podman stop -t 300 penumbra-agent
```

## What an agent does on its host

**The devices.** umbra cannot use every GPU: one may be too old, or its driver
may be. So an agent asks umbra for the host's devices, and which GPUs it can
use. It runs `umbra devices --json` in the farm's umbra image, in a container
named `penumbra-question` that it removes afterwards. The container gets the
host's GPUs when the host shows any. Until umbra has answered, the host counts
as one without a GPU, and takes the tasks of CPU jobs. The first answer may take
a while, since the host downloads the image for it. `penumbra host` then shows
the CPUs and the GPUs, and `penumbra host <name>` each device (see
[Looking at a host](#looking-at-a-host)). If there are fewer GPUs than you
expect, `podman logs penumbra-agent` says why. If the question itself fails, the
agent asks again a minute later. Once umbra has answered, the agent asks again
only when it restarts. So restart the agent after you change a GPU or its
driver.

The agent also reads the host's software as it starts: podman's version and the
host's OS, which podman gives, and the kernel's release.

**OptiX's cache.** Before a GPU renders, OptiX, NVIDIA's library for tracing
rays, compiles umbra's programs for that GPU and its driver. That takes
seconds, and OptiX keeps the result in a cache on disk, so that the next run
finds it there. A container's files go with the container, so the agent keeps
the cache in a podman volume, `penumbra-optix-cache`, that outlives the tasks.
Each task of a GPU job mounts it at `/var/cache/optix`, and the containers of
the host share it. podman makes the volume for the first task that needs it.
So the first GPU task on a host, and the first after an upgrade of umbra or of
the driver, compile; the others start at once. The task's log says how long a
compile took, and so does the stats file of its first frame.

The volume lives in the storage of the farm's user. With rootless podman, that
is `~/.local/share/containers/storage/volumes/penumbra-optix-cache/` by
default, and `podman volume inspect penumbra-optix-cache` gives its path. The
cache holds some 15 MiB for each build of umbra and driver. To clear it,
remove the volume when no task of a GPU job runs on the host; the next task
makes it again:

```sh
podman volume rm penumbra-optix-cache
```

The agent also frees the host's disk: it removes the umbra images that no
unfinished job uses. It keeps the farm's own. The penumbra images of the
versions that the agent ran before stay; `podman image prune` removes them.

**Stopping an agent.** An agent that stops, as with
`systemctl --user stop penumbra-agent` or `podman stop -t 300 penumbra-agent`,
stops its task, umbra writes what it has to a checkpoint, and
the engine puts the task back into the queue for another host. An agent that
is killed instead leaves its task's container running. If you start the agent
again within L, it finds the container and goes on with it. After L, the
engine gives the task to another host while the container still runs. So
before you leave a host without its agent, make sure that no `penumbra-<number>`
container runs on it.

## Installing the command line

Install the wheel with pipx, and say where the engine is:

```sh
pipx install https://github.com/sergioffpc/umbra/releases/download/vX.Y.Z/penumbra-X.Y.Z-py3-none-any.whl
export PENUMBRA_ENGINE=http://engine.example:8740
```

Put the `export` line into `~/.bashrc` to keep it. `--engine` names another
engine for one command.

To complete the commands and options with Tab in bash:

```sh
mkdir -p ~/.local/share/bash-completion/completions
penumbra completion bash >~/.local/share/bash-completion/completions/penumbra
```

## Rendering a job

```sh
penumbra render /mnt/shots/shot010.usda --frames=1..240 --chunk=8 \
  --root=/mnt/renders
```

This renders the frames 1 to 240 in 30 tasks of 8 frames each, and prints the
id of the job, by which the other commands know it:

```text
job 12 queued: 30 tasks
```

The options are:

- `--frames`, `--step`, `--render-settings` and `--root`, which mean the same
  as for `umbra render`. They choose the frames, the scene's render settings,
  and the directory that the run directories go into. Without `--root`, that
  is `output` in the current directory, which then has to be on a mount of the
  farm;
- `--devices`, the kind of device that the job renders on: `all,cpu`, the
  default, or `all,gpu`. A task uses every device of that kind on its host.
  Any other value of umbra's is refused, since the hosts of a farm differ;
- `--chunk`, the frames of a task, 1 by default. With small tasks, the last
  frames of a job spread over many hosts. But every task loads the scene
  again, so a scene that takes long to load wants larger ones;
- `--image`, another umbra image than the farm's, of the same release;
- `--name`, the name that `penumbra status` shows, `<scene>/<settings>` by
  default;
- `--wait`, which waits until the job has finished (see below).

Before it queues the job, penumbra checks it on your machine, so that a
mistake shows now and not hours later on a host:

1. It refuses a scene or a root outside the farm's mounts.
2. It downloads the umbra image, and finds its **digest**. A digest is computed
   from the contents of the image, so it always names the same one. Every task
   of the job runs that digest.
3. It runs `umbra render --dry-run` in the image, which makes umbra's checks
   without rendering (see
   [Checking a render without rendering it](../umbra/README.md#checking-a-render-without-rendering-it)).
   If umbra refuses the scene, the settings or the frames, penumbra refuses
   the job with umbra's message. It also refuses an image of another umbra
   than its own version and commit, and a scene without animation, which has
   no frames to split.
4. It splits the frames into tasks. A task has the name of its run directory:
   `1-8`, `9-16` and so on, or `1-15x2` with a step of 2.
5. It looks at the run directory of each task, and decides by the first line
   of this table that holds:

   | The run directory | The task |
   | --- | --- |
   | is missing or empty | starts |
   | has a checkpoint, a file that umbra goes on from: `checkpoint.<frame>` | resumes |
   | has a `stats.<frame>.json` for each frame of the task | is completed already, and is not queued |
   | holds anything else | is refused, and the whole job with it |

   For a refused job, the message names each such run directory. Look at what
   it holds, and remove it to render the task again.
6. It queues the tasks that are left. The engine refuses a job if one of its
   run directories belongs to a job that is still in the queue.

**The kind of device.** CPUs and GPUs do not render quite alike, for example
at the edge of a hair, and an animation with both could flicker. So a job has
one kind, which never changes. If a task is interrupted, it goes on with the
same kind.

| Host | Takes |
| --- | --- |
| without a GPU that umbra can use | tasks of CPU jobs |
| with one | tasks of GPU jobs first; those of CPU jobs when no task of a GPU job waits |

A GPU job waits for a host with a GPU, and never moves to CPUs.

penumbra also refuses a job if one of its run directories holds work of the
other kind: a checkpoint, or a frame, also of a completed task. The message
names each such directory, and its kind. Either go on with the other
`--devices`, or render into another `--root`:

```text
penumbra: the job is refused, since it renders on CPU devices: the run directory '/mnt/renders/shot010/final/9-16' holds work of GPU devices. Go on with --devices=all,gpu, or render into another --root
```

If every task is completed already, penumbra says so and queues nothing.

With `--wait`, `penumbra render` waits for the job, and exits as
`umbra render` would. So a script can use it in the same way:

| Exit status | Means |
| --- | --- |
| 0 | every task completed |
| 75 | the job was stopped |
| 1 | a task failed or was cancelled, or penumbra could not download the image or reach the engine |
| 2 | the job was refused |

Without `--wait`, 0 means that the job is queued.

## What happens to a task

A host takes the task and runs umbra. When umbra ends, its exit status, the
number that every program ends with, decides what comes next:

| umbra's exit status | The task |
| --- | --- |
| 0 | is completed |
| 75 | was suspended: umbra wrote a checkpoint and the images so far, or had not started yet. The task goes back into the queue, first of its job |
| 1, a signal, or any other | goes back into the queue, up to `retries` times, and then has failed |
| 2 | has failed: a usage error, which another try would repeat |
| 130 | is cancelled, by someone on its host. Its files stay, and it resumes from its last checkpoint when the job is rendered again |

A task that fails leaves the other tasks of its job running.

A task may also end for reasons that are not its own. It then goes back into
the queue, first of its job, and this does not count as a retry:

- **The host is lost.** It sent no heartbeat for more than L seconds, because
  it crashed or lost the network.
- **The host does not have the task.** The engine gave it out, but umbra never
  started, as when the agent was killed before that, or the network lost the
  engine's answer. The host does not have it either once someone removes its
  container, as with `podman rm -f`.
- **The host has a fault.** It could not download the job's image, could not
  start its container, or went down while the container ran and came back
  within L. After K faults in a row, the engine puts the host in
  **quarantine**: the host takes no work until someone enables it (see
  [Taking a host out](#taking-a-host-out)).

A task that goes back into the queue resumes from its checkpoint. umbra writes
one when it is suspended, and every 15 minutes while it renders. An image may
be there before its frame is finished: while a frame has a checkpoint, its
image has fewer samples than it will have. A task that
is killed before its first checkpoint, but after it wrote an image, cannot go
on. umbra refuses its run directory, since it cannot tell whose files these
are, and the task fails with exit status 2. Remove the run directory, and
render the job again.

## Denoising a job

```sh
penumbra render  /mnt/shots/shot010.usda --frames=1..240 --root=/mnt/renders
# job 12 queued: 240 tasks
penumbra denoise /mnt/shots/shot010.usda --root=/mnt/renders --after=12
# job 13 queued, after job 12
```

A render job leaves each frame with its noise. `penumbra denoise` submits a job
that takes the noise out, with `umbra denoise` (see
[Denoising the frames](../umbra/README.md#denoising-the-frames)). The job has
one task, which runs `umbra denoise` once, on one host, over every frame of the
scene's run directories under the root. It has no run directory of its own.

The options are:

- `--after=<job>`, the job to follow. Without it, the job may run at once, on
  the frames that are on disk;
- `--render-settings`, `--root`, `--frames` and `--overwrite`, which mean the
  same as for `umbra denoise`. They have to be those of the job that it
  follows: its scene, its `--render-settings` and its `--root`. `--overwrite`
  denoises again the frames that have the layer `umbraDenoise`. Without it,
  penumbra replaces nothing that exists, as umbra does;
- `--devices`, `--image`, `--name` and `--wait`, as for `penumbra render`. The
  kind of device of a denoise need not be that of its render: a CPU render may
  be denoised on GPUs.

Before it queues the job, penumbra checks it on your machine, in the job's
image, with `umbra denoise --dry-run` (see
[Checking a denoise without denoising](../umbra/README.md#checking-a-denoise-without-denoising)).
The dry run reads no frame, so the job can be checked before its frames are
rendered. If umbra refuses it, penumbra refuses the job with umbra's message.
The engine refuses an `--after` that it does not know, a job of another scene,
settings or root, and a job that was stopped or failed, since the new job would
never run.

**The job that it follows.** While that job is queued or running, the denoise
job waits, and `penumbra status` says on which job. Once that job ends:

| The job that it follows | The denoise job |
| --- | --- |
| completed | its task may be taken by a host of its kind of device |
| is stopped | is stopped, without running |
| failed, or a task of it was cancelled | fails, without running; the reason names the job |

`penumbra stop` of the render job stops the denoise job too, whether it waits
or runs, also once the render job has completed. A job may follow a
denoise job in the same way.

**The task.** `umbra denoise`'s exit status decides what comes next:

| `umbra denoise` exits with | The task |
| --- | --- |
| 0 | is completed |
| 75 | goes back into the queue, without counting a retry. The frames that it denoised keep their layer |
| 1, a signal, or any other | goes back into the queue, up to `retries` times, and then has failed |
| 2 | has failed: a usage error, which another try would repeat |

A task that goes back into the queue runs `umbra denoise` again. It skips the
frames that have the layer `umbraDenoise`, so it goes on where the last
invocation stopped. With `--overwrite`, it denoises every frame again.

umbra exits with 75 on SIGTERM, whether someone stopped the job or its host
went down. If someone stopped the task, with `penumbra stop` of the denoise job
or of the job that it follows, every status but 0 leaves it stopped, as for
every task.

To go on with a render job that was stopped, render it again (see [Stopping and
resuming a job](#stopping-and-resuming-a-job)), and submit the denoise job
again, after the new job's number.

With `--wait`, `penumbra denoise` waits for the job, and exits as
`penumbra render --wait` does: 0 when the denoise completed, 75 when it was
stopped, 1 when it failed, and 2 when it was refused.

## Encoding a job

```sh
penumbra render  /mnt/shots/shot010.usda --frames=1..240 --root=/mnt/renders
# job 12 queued: 240 tasks
penumbra denoise /mnt/shots/shot010.usda --root=/mnt/renders --after=12
# job 13 queued, after job 12
penumbra encode  /mnt/shots/shot010.usda --root=/mnt/renders --after=13
# job 14 queued, after job 13
```

`penumbra encode` submits a job that makes a movie of each render product,
with `umbra encode` (see
[Making a movie](../umbra/README.md#making-a-movie)). The job has one task,
which runs `umbra encode` once, on one host, over the frames of the scene's run
directories under the root. It has no run directory of its own. The movies go
into the settings' directory, beside the run directories.

The options are:

- `--after=<job>`, the job to follow, as for `penumbra denoise`: a denoise job,
  for movies of the denoised frames, or a render job. Without it, the job may
  run at once, on the frames that are on disk;
- `--render-settings`, `--root`, `--layer` and `--overwrite`, which mean the
  same as for `umbra encode`. `--render-settings` and `--root` have to be those
  of the job that it follows. `--layer` names the layer that the movies show.
  Without it, umbra chooses: `umbraDenoise` when every frame has it. Without
  `--overwrite`, penumbra replaces no movie that exists, as umbra does;
- `--image`, `--name` and `--wait`, as for `penumbra render`.

`umbra encode` encodes on the CPU, so an encode job is a CPU job, and takes no
`--devices`. A host without a GPU takes it, and a host with one takes it when
no task of a GPU job waits.

Before it queues the job, penumbra checks it on your machine, in the job's
image, with `umbra encode --dry-run`, given `--overwrite` when you give it (see
[Checking an encode without encoding](../umbra/README.md#checking-an-encode-without-encoding)).
The dry run reads no frame, so the job can be checked before its frames are
rendered. A movie that exists makes umbra refuse the job, and penumbra queues
nothing:

```text
penumbra: umbra refuses the job: error: encode: '/mnt/renders/shot010/final/shot010-beauty.mp4' exists already; give --overwrite to replace it
```

Two encode jobs of one scene, settings and root would write the same movies,
so the engine refuses an encode job while another of the same movies is queued
or running. The engine refuses an `--after` as for a denoise job. The job that
it follows
decides the encode job as it decides a denoise job: the encode job waits while
that job is queued or running, runs once it completed, is stopped when it is
stopped, and fails when it fails. `penumbra stop` of that job stops it too.

**The task.** `umbra encode`'s exit status decides what comes next, as for a
denoise task:

| `umbra encode` exits with | The task |
| --- | --- |
| 0 | is completed |
| 75 | goes back into the queue, without counting a retry. The movies that it wrote are complete |
| 1, a signal, or any other | goes back into the queue, up to `retries` times, and then has failed |
| 2 | has failed: a usage error, which another try would repeat |

A movie always has the same name, so a task that goes back into the queue
finds the movies that its last invocation wrote. Every invocation after the
first gives `--overwrite`, and encodes every movie again (see [Stopping an
encode](../umbra/README.md#stopping-an-encode)). The check before the job was
queued refused any movie that was there, so the movies that the task replaces
are its own.

If someone stopped the task, with `penumbra stop` of the encode job or of the
job that it follows, every status but 0 leaves it stopped, as for every task.

With `--wait`, `penumbra encode` waits for the job, and exits as
`penumbra render --wait` does: 0 when the encode completed, 75 when it was
stopped, 1 when it failed, and 2 when it was refused.

## Following a job

```sh
penumbra status            # the jobs
penumbra status 12         # the tasks of job 12
penumbra log 12            # the invocations of job 12
penumbra log 12/1-8        # each invocation of task 1-8, and its output
penumbra log -f 12         # job 12's output as it comes; every job without one
```

`penumbra status` shows how many tasks of each job are done, out of all, and
how many have failed or were cancelled. `KIND` is the job's kind, `render`,
`denoise` or `encode`, `DEVICES` its kind of device, and `AFTER` the job that
it follows. Here job 12 has 24 frames, 8 per task, and job 13 denoises them
once job 12 completed:

```text
JOB  NAME           USER  KIND     DEVICES  STATE    DONE  FAILED  AFTER
12   shot010/final  ana   render   gpu      running  1/3   0       -
13   shot010/final  ana   denoise  gpu      queued   0/1   0       12
job 13 waits: job 12 has to complete first
```

A line below the table says why a job waits: for the job that it follows, or,
for a GPU job, for a host with a GPU:

```text
job 14 waits: no enabled host has a GPU that umbra can use
```

Another says why a job ended without running, when the job that it follows did
not complete:

```text
job 13 failed: job 12, which it follows, failed
```

For one job, it shows each task with the host that ran it last. The one task
of a denoise job is named `denoise`, and its frames are those of its
`--frames`, or `all`. The one task of an encode job is named `encode`, and
its frames are `all`. `ATTEMPTS`
counts how often the task failed in a way that is worth a retry:

```text
TASK   FRAMES  STATE      HOST   ATTEMPTS
1-8    1..8    completed  gpu01  0
9-16   9..16   running    gpu02  1
17-24  17..24  queued     -      0
```

`penumbra log -f` shows what umbra prints on all the hosts, until you press
Ctrl-C. Each line starts with its job, its task and its host. A line that
starts with `penumbra` is from the engine, such as that a task completed, was
lost or is tried again. Each job has a color. `--no-color`, the variable
`NO_COLOR`, or an output that is not a terminal turns the colors off.

The output reaches the engine with the heartbeats, so it is up to H seconds
late.

The engine forgets a finished job, and what umbra printed for it, after the
retention period. The run directories and the images stay.

## Stopping and resuming a job

```sh
penumbra stop 12           # every task of job 12
penumbra stop 12/1-8       # one task
```

A stop of a job also stops the jobs that follow it, at once (see [Denoising a
job](#denoising-a-job)). The tasks that wait leave the queue at once. A task that runs hears of the stop
with the next heartbeat of its host. umbra then gets the signal SIGTERM,
writes its checkpoint, and exits with 75. If it takes longer than the grace
period, podman ends it at once. The task then resumes from its last periodic
checkpoint. If the host still downloads the image, umbra does not start.
penumbra deletes nothing.

To resume the job, render it again with the same options, `--devices` among
them, and the same `--chunk`. These give the same run directories, and what
each holds says where its task goes on (see [Rendering a
job](#rendering-a-job)). The tasks that completed are left out. This also
works after a task failed and you corrected the cause, and after the engine
has forgotten the job. penumbra does not submit again the jobs that followed
it: submit again the denoise job and the encode job that were stopped with it,
each with `--after` the new number of the job that it follows. An encode job
that was stopped may have left movies, so submit it again with `--overwrite`.

## Looking at the farm

```sh
penumbra farm          # the engine, the totals of the hosts, and the hosts
penumbra farm --json   # the engine's view of the farm, as one object
```

`penumbra farm` shows the farm as a whole: the engine and how long it has run,
the umbra image that a job takes when it names none, the shared mounts, the
kind of the engine's database, what the hosts add up to, and then the table of
`penumbra host`:

```text
engine   http://engine.example:8740   penumbra X.Y.Z (a1b2c3d), up 3 days
umbra    ghcr.io/sergioffpc/umbra:X.Y.Z
mounts   /mnt/renders, /mnt/shots
database PostgreSQL
hosts    12: 10 enabled, 1 disabled, 1 offline
devices  22 CPU nodes, 1 408 cores, 5.5 TiB, on the 11 hosts online
         20 GPUs: 16 × NVIDIA RTX 6000 Ada (48 GiB), 4 × NVIDIA L4 (24 GiB)
         2 GPUs that umbra cannot use: 2 × NVIDIA GeForce RTX 4090 (24 GiB), older than sm_120
unknown  the devices of cpu03, whose agent has not sent them

HOST   STATE             TASK     CPUS                          GPUS              MEMORY   WHY
cpu03  enabled           -        unknown                       unknown           128 GiB
gpu01  enabled           -        2 × AMD EPYC 9354 (64 cores)  2 × RTX 6000 Ada  256 GiB
gpu02  enabled           12/9-16  2 × AMD EPYC 9354 (64 cores)  2 × RTX 6000 Ada  256 GiB
gpu07  disabled          -        2 × AMD EPYC 9354 (64 cores)  none              256 GiB  disabled
gpu08  enabled, offline  -        2 × AMD EPYC 9354 (64 cores)  2 × L4            256 GiB  offline; penumbra X.Y.W, not the engine's X.Y.Z
…
```

- `database` is SQLite, PostgreSQL or MariaDB. It never shows the URL, the
  server or a password.
- `hosts` counts each host once: as offline, whatever its state, or else by
  its state.
- `devices` adds up the CPU nodes, their cores and memory, and the GPUs of the
  hosts that are not offline, and says how many those are. The GPUs are those
  that umbra can use, grouped by model and memory. Those that it cannot use
  have a line of their own, with why.
- `unknown` names the hosts that are counted but whose agents have not sent
  their devices. They add none to the totals.
- A host whose penumbra is of another version than the engine's says its own
  in `WHY`. The engine gives it no work until its agent moves to the engine's
  version.

`--json` prints the engine's view, `GET /api/v1/farm/view`, with the engine's
URL as `engine`. Its `host_counts` holds the counts, `devices` the totals, and
`hosts` each host as `penumbra host --json` shows it.

## Looking at a host

```sh
penumbra host                  # the hosts
penumbra host gpu01            # one host, with each of its devices
penumbra host --json           # the engine's view of the hosts, as JSON
penumbra host gpu01 --json     # the engine's view of one host
```

`penumbra host` shows what each host runs, what it has, and why it takes no
work. `CPUS` names the host's CPUs, one per NUMA node, grouped by model with
their cores added up. `GPUS` names the GPUs that umbra can use, grouped by
model:

```text
HOST   STATE     TASK     CPUS                          GPUS              MEMORY   WHY
gpu01  enabled   -        2 × AMD EPYC 9354 (64 cores)  2 × RTX 6000 Ada  256 GiB
gpu02  enabled   12/9-16  2 × AMD EPYC 9354 (64 cores)  2 × RTX 6000 Ada  256 GiB
gpu07  disabled  -        2 × AMD EPYC 9354 (64 cores)  none              256 GiB  disabled
cpu03  enabled   -        unknown                       unknown           128 GiB
```

`offline` after the state means that the host's agent said goodbye, or has
sent no heartbeat for more than L seconds. A host in quarantine shows the
fault that put it there. `unknown` means that the host's agent has not sent its
devices yet: umbra has not answered it, or the farm's umbra image is older than
the hardware in `umbra devices --json`.

`penumbra host <name>` shows one host: its state and task, the versions of
penumbra and podman, the OS and the kernel, when the agent started, the farm's
mounts, then each CPU node with its caches, each GPU that umbra can use, the
NVIDIA driver, and the GPUs that umbra cannot use, with why:

```text
gpu01    enabled, idle   penumbra X.Y.Z   podman 5.4.2   ubuntu 26.04   kernel 6.17.0-8-generic
started  2026-12-30 09:12:44
mounts   /mnt/renders, /mnt/shots
cpu0     AMD EPYC 9354, NUMA node 0, 32 cores, 64 threads, 128 GiB
         L1d 32 KiB per core, L2 1 MiB per core, L3 32 MiB per 8 cores
cpu1     AMD EPYC 9354, NUMA node 1, 32 cores, 64 threads, 128 GiB
gpu0     NVIDIA RTX 6000 Ada, 48 GiB, compute 8.9, NUMA node 0
gpu1     NVIDIA RTX 6000 Ada, 48 GiB, compute 8.9, NUMA node 1
driver   580.82
unusable none
```

A CPU node whose caches are those of the node before it leaves them out. A host
that takes no work has a line `why` with the reason. A name of no host is a
usage error, which lists the hosts.

## Taking a host out

```sh
penumbra host disable gpu07    # takes no more tasks; the one it runs finishes
penumbra host enable gpu07     # back in the farm, out of quarantine too
```

A host in quarantine shows the fault that put it there in `penumbra host`.
Correct the cause, then enable the host.

## Scripting the farm: the HTTP API

A script can do everything that the command line does to the engine. Both use
the engine's public HTTP API. The engine describes the API itself: as a page
at `/docs`, and as an OpenAPI document, which programs can read, at
`http://engine.example:8740/openapi.json`. These two need no token. Every call
under `/api/v1` needs the farm token, in a header:

```sh
export PENUMBRA_ENGINE=http://engine.example:8740
TOKEN=$(cat ~/.config/penumbra/token)
api() { curl -sS -H "Authorization: Bearer ${TOKEN}" "$@"; }
api "${PENUMBRA_ENGINE}/api/v1/farm"
# {"version":"X.Y.Z","image":"ghcr.io/sergioffpc/umbra:X.Y.Z","mounts":["/mnt/renders","/mnt/shots"]}
api "${PENUMBRA_ENGINE}/api/v1/farm/view"   # what penumbra farm shows
api "${PENUMBRA_ENGINE}/api/v1/farm/host"   # what a host needs to join
# {"version":"X.Y.Z","image":"ghcr.io/sergioffpc/penumbra:X.Y.Z","mounts":[…],"grace":300.0}
```

**What a script checks before it submits a job.** The engine does not check a
job against the files. `penumbra render` does that before it submits, and a
script has to do it too. Otherwise its tasks fail on the hosts, one after
another, with umbra's usage error, exit status 2.

1. The scene and the root are absolute paths inside the farm's `mounts`.
2. The image is named by its digest: `<repository>@sha256:<digest>`. Pull the
   farm's `image`, or another one, and ask podman for the digest with
   `podman image inspect --format '{{index .RepoDigests 0}}'`.
3. `umbra render --dry-run`, in that image and with the farm's mounts at the
   same paths, accepts the scene, the settings and the frames. It prints the
   parent of the run directories, the time codes of the frames, and the kind
   of device of each checkpoint in the run directories (see
   [Checking a render without rendering it](../umbra/README.md#checking-a-render-without-rendering-it)).
4. The frames are split into tasks of consecutive frames. Each task has the
   name that umbra gives its run directory: `<a>-<b>`, or `<a>-<b>x<step>` if
   the step is not 1. Its `directory` is the parent from step 3, joined with
   that name.
5. The run directory of each task is read as `penumbra render` reads it (see
   [Rendering a job](#rendering-a-job)). Submit the tasks that start or
   resume. Leave out those that are completed. A task whose run directory
   holds anything else cannot render until the directory is removed. No run
   directory holds work of the other kind of device: `checkpoints` in the
   line of step 3 gives the kind of a checkpoint, and `kind` in a frame's
   `stats.<frame>.json`, under `render_nodes` and `devices`, that of the frame.

**Submit the job.** The engine answers 201 with the job, which holds its
`id`:

```sh
api -X POST -H 'Content-Type: application/json' \
  "${PENUMBRA_ENGINE}/api/v1/jobs" -d @- <<'JSON'
{
  "name": "shot010/final",
  "user": "ana",
  "scene": "/mnt/shots/shot010.usda",
  "settings": null,
  "root": "/mnt/renders",
  "image": "ghcr.io/sergioffpc/umbra@sha256:…",
  "device_kind": "gpu",
  "tasks": [
    {"name": "1-8", "first": 1, "last": 8, "step": 1,
     "directory": "/mnt/renders/shot010/final/1-8"},
    {"name": "9-16", "first": 9, "last": 16, "step": 1,
     "directory": "/mnt/renders/shot010/final/9-16"}
  ]
}
JSON
```

`settings` is the name that `--render-settings` takes. `null` leaves the
choice to the scene. `device_kind` is `cpu` or `gpu`, and `cpu` if it is left
out.

**Submit a denoise job.** It has `"kind": "denoise"` and no `tasks`: the engine
makes its one task. `after` is the id of the job that it follows, or `null`.
`frames` is the `--frames` of `umbra denoise`, or `null` for every frame on
disk, and `overwrite` is `true` or `false`. Check it first with
`umbra denoise --dry-run`, in the job's image, as a render is checked with its
own dry run:

```sh
api -X POST -H 'Content-Type: application/json' \
  "${PENUMBRA_ENGINE}/api/v1/jobs" -d @- <<'JSON'
{
  "kind": "denoise",
  "after": 12,
  "name": "shot010/final",
  "user": "ana",
  "scene": "/mnt/shots/shot010.usda",
  "settings": null,
  "root": "/mnt/renders",
  "image": "ghcr.io/sergioffpc/umbra@sha256:…",
  "device_kind": "gpu",
  "frames": null,
  "overwrite": false
}
JSON
```

**Submit an encode job.** It has `"kind": "encode"` and no `tasks`, as a
denoise job. `layer` is the `--layer` of `umbra encode`, or `null` for umbra's
choice, and `overwrite` is `true` or `false`. Its `device_kind` is `cpu`, and
it has no `frames`. Check it first with `umbra encode --dry-run`, given
`--overwrite` when `overwrite` is `true`:

```sh
api -X POST -H 'Content-Type: application/json' \
  "${PENUMBRA_ENGINE}/api/v1/jobs" -d @- <<'JSON'
{
  "kind": "encode",
  "after": 13,
  "name": "shot010/final",
  "user": "ana",
  "scene": "/mnt/shots/shot010.usda",
  "settings": null,
  "root": "/mnt/renders",
  "image": "ghcr.io/sergioffpc/umbra@sha256:…",
  "layer": null,
  "overwrite": false
}
JSON
```

The engine answers 409 to an `after` that it does not know, to a job of another
`scene`, `settings` or `root`, and to a job that was stopped or failed. It
answers 422 to a render without `tasks`, to a denoise or an encode with them,
to a `layer` of another kind than an encode, and to an encode with `frames` or
on GPUs.

**Follow its state and its output:**

```sh
api "${PENUMBRA_ENGINE}/api/v1/jobs"                  # every job
api "${PENUMBRA_ENGINE}/api/v1/jobs/12"               # job 12 with its tasks
api "${PENUMBRA_ENGINE}/api/v1/jobs/12/tasks/1-8"     # one task
api "${PENUMBRA_ENGINE}/api/v1/jobs/12/invocations"   # its invocations
api "${PENUMBRA_ENGINE}/api/v1/invocations/31/output" # one's output, as text
api -N "${PENUMBRA_ENGINE}/api/v1/output?job=12"      # its output as it comes
```

`waits` in a job says why no host can take its queued tasks, and is `null` when
one can. `kind` is `render`, `denoise` or `encode`, and `after` the job that it
follows.
`reason` says why it ended without running, when the job that it follows did
not complete. The task of a denoise or an encode job has no `first`, `last` or
`directory`:
they are `null`. The `state` of a job is `queued`, `running`, `completed`, `failed` or
`stopped`. That of a task may also be `cancelled`. A job with a cancelled
task, and with none that waits or runs, is `failed`.

`/output` sends one JSON object per line, from the moment of the call until
the client closes it. Its `kind` says what it is:

- `"output"`: a line that umbra printed, with its `job`, `task`, `host` and
  `invocation`;
- `"event"`: something that happened, such as that a task completed.

Give `job` more than once to follow several jobs, or leave it out to follow the
whole farm.

**Stop a job, or one task.** The tasks that run write their checkpoints, and
the rest leave the queue:

```sh
api -X POST "${PENUMBRA_ENGINE}/api/v1/jobs/12/stop"
api -X POST "${PENUMBRA_ENGINE}/api/v1/jobs/12/tasks/1-8/stop"
```

**Take a host out, and back:**

```sh
api "${PENUMBRA_ENGINE}/api/v1/hosts"
api -X POST "${PENUMBRA_ENGINE}/api/v1/hosts/gpu07/disable"
api -X POST "${PENUMBRA_ENGINE}/api/v1/hosts/gpu07/enable"
```

**Errors.** A call that fails answers with one JSON shape, and a message that
a person can read. The command line prints the same message:
`{"error": {"status": 409, "message": "job 12 is completed: nothing to stop"}}`.

| Status | Means |
| --- | --- |
| 401 | the farm token is missing, or is not the farm's |
| 404 | there is no such job, task, invocation or host |
| 409 | the call makes no sense for the state of the farm: a job whose run directories belong to a job still in the queue, a job or task with nothing to stop, or a host that is disabled or enabled already |
| 422 | the request does not fit the API: a field is missing, unknown or out of range, or two tasks of a job have one name or one run directory |

An address or a method that the API does not have answers 404 or 405 in
another shape, `{"detail": "Not Found"}` or
`{"detail": "Method Not Allowed"}`.
