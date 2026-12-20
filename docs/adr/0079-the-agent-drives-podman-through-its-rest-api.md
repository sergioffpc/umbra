# The agent drives podman through its REST API, and the penumbra image is chiseled

This decision revises two records:

- docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md. The agent
  ran podman's command line against the host's socket. It now speaks
  podman's libpod REST API over that socket, and its image holds no podman.
- docs/adr/0005-releases-are-a-chiseled-image.md. The penumbra image is
  chiseled too, as umbra's image is, with Python as its one program.

## Why

The first nightly run scanned the penumbra image as a release does. Grype
then fails on any finding, from negligible up, fixed or not. The image was a
full Ubuntu 26.04 with `ca-certificates`, `podman`, `python3` and
`python3-venv`. Grype found 71 vulnerabilities in it. Most were in the
container engine: crun, podman, netavark, containers-common and
containers-image. The others were in Ubuntu's base: coreutils, tar, dash,
util-linux, dpkg, openssl and python3.14. No nightly run, and no release,
could pass.

The agent ran `podman --url <socket>`. With `--url`, the binary is only a
client: the containers run in the host's podman. The `podman` package still
brought the whole engine, which the image never used. The engine,
`penumbra engine`, shares the image and never touches containers.

## The decision

- **The agent speaks the libpod API.** It reaches the socket of the host's
  farm user through httpx, which penumbra already depends on. Eight calls do
  the agent's work: pull an image, create and start a container, list the
  containers by label, read a container's log, stop it, remove it, list the
  images and remove one.
- **The agent asks for version 4.0.0.** podman serves the libpod calls only
  under a version prefix, `/v<version>/libpod/`. 4.0.0 is the oldest libpod
  API that podman 4 and podman 5 declare, so the agent works with either.
- **A container keeps its options.** It has the labels, the host's network
  and UTS namespace, root as its user, the CDI device of the GPUs and the
  bind mounts that `podman run` gave it.
- **An error keeps podman's message.** podman answers a failed call with a
  JSON body whose `message` says what failed. A failed pull answers 200,
  with the error in its report. Either becomes a `PodmanError` with that
  message, as podman's stderr did.
- **The penumbra image is chiseled.** Chisel cuts Python 3.14 and the
  libraries it loads from Ubuntu 26.04, as it cuts umbra's libraries:
  - The slices come from `canonical/chisel-releases`, at the commit that
    `docker/umbra.Dockerfile` pins, and from `docker/chisel/slices/`.
  - Of the standard library, the image holds the slices that penumbra and
    its dependencies import.
  - A build stage on Ubuntu makes penumbra's virtual environment, as
    before: the dependencies by hash and as wheels, then penumbra's wheel.
    The image takes the environment and penumbra's bash completion.
  - The image runs as UID and GID 65532. It has no shell, no package
    manager and no podman, crun or netavark.
- **The image holds no CA bundle of Ubuntu.** httpx verifies TLS with
  certifi's bundle, which `requirements.txt` pins. A farm whose proxy has a
  private CA mounts its bundle and names it with `SSL_CERT_FILE`.

## Considered options

- **A podman client library for Python.** Rejected: one more dependency,
  pinned by hash, for eight calls that httpx makes.
- **podman's static remote client, alone in the image.** Rejected: a Go
  binary with findings of its own, and a download to pin per architecture,
  for the same eight calls.
- **podman's Docker-compatible API.** Rejected: the libpod API is podman's
  own. It takes the options of `podman run` as podman's command line does,
  CDI devices and the UTS namespace among them.
- **A minimal Python image of another vendor.** Rejected: its Python and
  libraries would come from another release than umbra's image, and would
  be scanned and updated apart from it.

## Consequences

- A host's podman must serve the libpod API at version 4.0.0: podman 4 or
  podman 5.
- A standard module that no slice holds fails penumbra with an
  `ImportError`. `python3 -m forge release --penumbra-image` runs the
  engine's and the agent's `--help`, which import their modules. A module
  imported only within a call fails only when the call runs.
- `python3 -m forge release --penumbra-image` checks that Python is the
  image's one program. `python3 -m forge release --penumbra-sbom` reads
  Chisel's manifest, as umbra's SBOM does.
- `docker/umbra.Dockerfile` and `docker/penumbra.Dockerfile` pin Chisel and
  its release of slices alike. A change of one is a change of both.
