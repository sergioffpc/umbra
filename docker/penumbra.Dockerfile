# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The penumbra image
# (docs/adr/0079-the-agent-drives-podman-through-its-rest-api.md): the
# engine, `penumbra engine`, and the agent, `penumbra agent`, of umbra's
# render farm manager, released with umbra and tagged as its release is. It
# is chiseled, as umbra's image is
# (docs/adr/0005-releases-are-a-chiseled-image.md): Python and the Ubuntu
# libraries it loads, cut with Chisel from Ubuntu 26.04, with no shell, no
# package manager and no podman. The agent speaks to the host's podman
# through its REST API, over the socket the agent's container is given.
#
#   /opt/penumbra/                a virtual environment of penumbra, from
#                                 the release's wheel, and of its
#                                 dependencies, pinned by hash
#                                 (apps/penumbra/requirements.txt)
#   /opt/penumbra/bin/penumbra    the entrypoint
#   /usr/bin/python3.14           Python, and its standard library in
#                                 /usr/lib/python3.14/
#   /usr/lib/<triplet>/           the Ubuntu libraries, with their copyright
#                                 files in /usr/share/doc/<package>/
#   /usr/share/bash-completion/completions/penumbra
#                                 penumbra's bash completion, for an image
#                                 built on this one that has a shell
#   /var/lib/chisel/              Chisel's manifest of the slices and files
#   /var/lib/penumbra             the working directory, and the engine's
#                                 data: its database and the invocations'
#                                 output
#
# It runs as penumbra, UID and GID 65532, which /etc/passwd and /etc/group
# name. The engine is started with its configuration and the farm token
# mounted, the agent with the podman socket of the host's farm user
# (apps/penumbra/README.md, "Starting the engine" and "Starting an agent on
# each host"). httpx verifies TLS with certifi's bundle, one of the pinned
# dependencies; SSL_CERT_FILE names another bundle, mounted in.
#
# Build from the repository root, with the wheel that python3 -m forge
# release --wheel wrote into DIR as the build context `wheel`:
#   docker buildx build -f docker/penumbra.Dockerfile \
#     --build-context wheel=DIR .
#
# The base is Ubuntu 26.04, pinned by digest as the toolchain image's, whose
# Python 3.14 the wheels of requirements.txt are built for. It is built for
# linux/amd64 and linux/arm64 alike: it compiles nothing.

# penumbra's virtual environment in /opt/penumbra, on Ubuntu's Python 3.14,
# whose path the release image keeps: the environment's python links to
# /usr/bin/python3.14. The dependencies go in by hash and as wheels only,
# then penumbra's own wheel without them, so pip resolves nothing; then pip
# itself leaves the environment, which needs it no more. penumbra then
# prints its bash completion into /completions, since the image has no
# shell to run it.
FROM ubuntu:26.04@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd AS venv
ARG DEBIAN_FRONTEND=noninteractive
SHELL ["/bin/bash", "-o", "errexit", "-o", "nounset", "-o", "pipefail", "-c"]
RUN apt-get update; \
  apt-get install --yes --no-install-recommends python3.14-venv; \
  rm -rf /var/lib/apt/lists/*
RUN --mount=type=bind,source=apps/penumbra/requirements.txt,target=/tmp/requirements.txt \
    --mount=type=bind,from=wheel,target=/tmp/wheel \
  python3.14 -m venv /opt/penumbra; \
  pip=(/opt/penumbra/bin/python -m pip --no-cache-dir \
    --disable-pip-version-check); \
  "${pip[@]}" install --require-hashes --only-binary :all: --no-deps \
    --requirement /tmp/requirements.txt; \
  "${pip[@]}" install --no-deps /tmp/wheel/penumbra-*.whl; \
  "${pip[@]}" uninstall --yes pip; \
  install -d /completions; \
  /opt/penumbra/bin/penumbra completion bash >/completions/penumbra

# Python and the Ubuntu libraries it loads, and their copyright files, cut
# by Chisel into /rootfs. Chisel and the release of the slices are those of
# docker/umbra.Dockerfile, pinned alike: canonical/chisel-releases at a
# commit of its branch for Ubuntu 26.04, with our slices of
# docker/chisel/slices/. The stage runs on the build's own platform, and
# Chisel cuts the packages of the target's architecture. Every download is
# verified by SHA-256.
FROM --platform=${BUILDPLATFORM} ubuntu:26.04@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd AS chisel
ARG BUILDARCH
ARG TARGETARCH
ARG CHISEL_VERSION=1.5.1
ARG CHISEL_SHA256_AMD64=caa1f84ef144c3311d95ee464c1b72dd237e99055a8c58b791a5591abd42d9a1
ARG CHISEL_SHA256_ARM64=081cd2fb438f735cc79a0e6310ffe43f3a06abb312027a7e4b59afa7a2399769
ARG CHISEL_RELEASES_COMMIT=660fe6b93063ce85286fb51f759cc55ddf24d9a1
ARG CHISEL_RELEASES_SHA256=83e24785e902c14fed2aac3b7829240a964269806ff608eac401816bc86913aa
ARG DEBIAN_FRONTEND=noninteractive
SHELL ["/bin/bash", "-o", "errexit", "-o", "nounset", "-o", "pipefail", "-c"]
WORKDIR /tmp/chisel
RUN apt-get update \
  && apt-get install -y --no-install-recommends ca-certificates curl \
  && rm -rf /var/lib/apt/lists/*
RUN case "${BUILDARCH}" in \
    amd64) readonly CHISEL_SHA256="${CHISEL_SHA256_AMD64}" ;; \
    arm64) readonly CHISEL_SHA256="${CHISEL_SHA256_ARM64}" ;; \
    *) echo "unsupported BUILDARCH: ${BUILDARCH}" >&2; exit 1 ;; \
  esac; \
  readonly GITHUB=https://github.com/canonical; \
  readonly RELEASE="${GITHUB}/chisel/releases/download/v${CHISEL_VERSION}"; \
  curl -fsSLo chisel.tar.gz \
    "${RELEASE}/chisel_v${CHISEL_VERSION}_linux_${BUILDARCH}.tar.gz"; \
  echo "${CHISEL_SHA256}  chisel.tar.gz" | sha256sum -c -; \
  curl -fsSLo chisel-releases.tar.gz \
    "${GITHUB}/chisel-releases/archive/${CHISEL_RELEASES_COMMIT}.tar.gz"; \
  echo "${CHISEL_RELEASES_SHA256}  chisel-releases.tar.gz" | sha256sum -c -; \
  tar -xzf chisel.tar.gz chisel; \
  install -d /chisel-releases; \
  tar -xzf chisel-releases.tar.gz -C /chisel-releases --strip-components=1
# The slices: base-files gives the directory tree, /etc/os-release and the
# manifest; python3.14-minimal gives the interpreter, with the modules of
# libpython3.14-minimal (ssl, json, logging, email among them). Of
# libpython3.14-stdlib, the slices hold the modules penumbra and its
# dependencies import: asyncio (ipc), sqlite3 (data-persistence), zoneinfo
# (data-types), timeit, which Mako imports (debug), and http.cookiejar,
# which httpx imports (internet). Each slice brings the libraries it loads
# and the copyright slice of its package. The user and group files are
# ours, without a shell for either.
RUN --mount=type=bind,source=docker/chisel/slices,target=/tmp/chisel/slices \
  source /etc/os-release; \
  if ! grep -Eq "^[[:space:]]+version: ${VERSION_ID}\$" \
    /chisel-releases/chisel.yaml; then \
    echo "the chisel release is not for Ubuntu ${VERSION_ID}" >&2; \
    exit 1; \
  fi; \
  for slice in slices/*.yaml; do \
    name="${slice##*/}"; \
    if [[ -e "/chisel-releases/slices/${name}" ]]; then \
      echo "canonical/chisel-releases slices ${name%.yaml} now:" \
        "delete docker/chisel/slices/${name}" >&2; \
      exit 1; \
    fi; \
    cp "${slice}" /chisel-releases/slices/; \
  done; \
  install -d /rootfs; \
  ./chisel cut --release /chisel-releases --root /rootfs \
    --arch "${TARGETARCH}" \
    base-files_base base-files_release-info base-files_chisel \
    python3.14-minimal_bins \
    libpython3.14-stdlib_data-persistence libpython3.14-stdlib_data-types \
    libpython3.14-stdlib_debug libpython3.14-stdlib_internet \
    libpython3.14-stdlib_ipc; \
  printf '%s\n' 'root:x:0:0:root:/root:/usr/sbin/nologin' \
    'penumbra:x:65532:65532:penumbra:/var/lib/penumbra:/usr/sbin/nologin' \
    >/rootfs/etc/passwd; \
  printf '%s\n' 'root:x:0:' 'penumbra:x:65532:' >/rootfs/etc/group; \
  install -d -o 65532 -g 65532 -m 0750 /rootfs/var/lib/penumbra

FROM scratch AS penumbra
COPY --from=chisel /rootfs/ /
COPY --from=venv /opt/penumbra/ /opt/penumbra/
COPY --from=venv /completions/penumbra /usr/share/bash-completion/completions/
USER 65532:65532
WORKDIR /var/lib/penumbra
ENTRYPOINT ["/opt/penumbra/bin/penumbra"]
CMD ["--help"]
