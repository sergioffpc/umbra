# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The penumbra image
# (docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md): the engine,
# `penumbra engine`, and the agent, `penumbra agent`, of umbra's render farm
# manager, released with umbra and tagged as its release is. On Ubuntu, with its
# Python and the podman client the agent drives the host's podman socket with:
#
#   /opt/penumbra/                a virtual environment of penumbra, from
#                                 the release's wheel, and of its
#                                 dependencies, pinned by hash
#                                 (apps/penumbra/requirements.txt)
#   /opt/penumbra/bin/penumbra    the entrypoint
#   /usr/share/bash-completion/completions/penumbra
#                                 penumbra's bash completion
#   /var/lib/penumbra             the working directory, and the engine's
#                                 data: its database and the invocations'
#                                 output
#
# It runs as penumbra, UID and GID 65532. The engine is started with its
# configuration and the farm token mounted, the agent with the podman
# socket of the host's farm user (apps/penumbra/README.md, "Starting the
# engine" and "Starting an agent on each host").
#
# Build from the repository root, with the wheel that python3 -m forge
# release --wheel wrote into DIR as the build context `wheel`:
#   docker buildx build -f docker/penumbra.Dockerfile \
#     --build-context wheel=DIR .
#
# The base is Ubuntu 26.04, pinned by digest as the toolchain image's, whose
# Python 3.14 the wheels of requirements.txt are built for. It is built for
# linux/amd64 and linux/arm64 alike: it compiles nothing.

FROM ubuntu:26.04@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd AS penumbra
ARG DEBIAN_FRONTEND=noninteractive
SHELL ["/bin/bash", "-o", "errexit", "-o", "nounset", "-o", "pipefail", "-c"]
RUN apt-get update; \
  apt-get install --yes --no-install-recommends \
    ca-certificates podman python3 python3-venv; \
  rm -rf /var/lib/apt/lists/*; \
  groupadd --gid 65532 penumbra; \
  useradd --uid 65532 --gid 65532 --no-create-home \
    --home-dir /var/lib/penumbra --shell /usr/sbin/nologin penumbra; \
  install -d -o 65532 -g 65532 -m 0750 /var/lib/penumbra
# The dependencies by hash and as wheels only, then penumbra's own wheel
# without them, so pip resolves nothing; then pip itself leaves the
# environment, which needs it no more.
RUN --mount=type=bind,source=apps/penumbra/requirements.txt,target=/tmp/requirements.txt \
    --mount=type=bind,from=wheel,target=/tmp/wheel \
  python3 -m venv /opt/penumbra; \
  pip=(/opt/penumbra/bin/python -m pip --no-cache-dir \
    --disable-pip-version-check); \
  "${pip[@]}" install --require-hashes --only-binary :all: --no-deps \
    --requirement /tmp/requirements.txt; \
  "${pip[@]}" install --no-deps /tmp/wheel/penumbra-*.whl; \
  "${pip[@]}" uninstall --yes pip; \
  mkdir -p /usr/share/bash-completion/completions; \
  /opt/penumbra/bin/penumbra completion bash \
    >/usr/share/bash-completion/completions/penumbra
USER 65532:65532
WORKDIR /var/lib/penumbra
ENTRYPOINT ["/opt/penumbra/bin/penumbra"]
CMD ["--help"]
