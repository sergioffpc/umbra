# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The release image of umbra (docs/adr/0005-releases-are-a-chiseled-image.md):
# umbra's installed tree under /opt/umbra on the Ubuntu libraries it loads,
# cut with Chisel from the Ubuntu release of the deps image, with no shell
# and no package manager. It is built natively for linux/amd64 and
# linux/arm64, each on a machine of its architecture
# (docs/adr/0029-linux-arm64-is-a-native-target.md), and the release joins
# the two into one manifest list:
#
#   /opt/umbra/bin/umbra          the entrypoint
#   /opt/umbra/lib/               the GPU module, the libraries
#                                 umbra builds or takes from the toolchain,
#                                 and usd/
#   /opt/umbra/plugin/usd/        OpenUSD's other plugins
#   /opt/umbra/share/licenses/    the license texts of umbra and of each
#                                 component under /opt/umbra
#   /opt/umbra/share/source/      FFmpeg.tar.gz, the corresponding source of
#                                 FFmpeg's LGPL libraries
#   /usr/share/bash-completion/completions/umbra
#                                 umbra's bash completion, for an image
#                                 built on this one that has a shell
#   /usr/lib/<triplet>/           the Ubuntu libraries, with their copyright
#                                 files in /usr/share/doc/<package>/
#   /var/lib/chisel/              Chisel's manifest of the slices and files
#   /work                         the working directory, for scenes and
#                                 outputs
#
# It runs as umbra, UID and GID 65532, which /etc/passwd and /etc/group name.
#
# Build from the repository root on the deps image the devcontainer pins
# (no submodules needed: the deps image carries the dependencies):
#   docker buildx build -f docker/umbra.Dockerfile \
#     --build-arg DEPS_IMAGE=ghcr.io/<owner>/umbra-deps:<tag> \
#     --build-arg DEPS_SHA256=<digest> \
#     --build-arg UMBRA_COMMIT="$(git rev-parse HEAD)" .
#
# The build context holds no git checkout. UMBRA_COMMIT gives umbra the
# commit it is built from (cmake/GenerateBuildInfo.cmake), which `umbra
# version` and the handshake show, and penumbra compares with its own. An
# image built without it has the commit "unknown".
#
# The deps image is pinned by the SHA-256 digest of its manifest list as well
# as named by its tag: the digest, which python3 -m forge image resolves from
# the registry, is what the build pulls, and the list gives the build the deps
# image of its own architecture.

ARG DEPS_IMAGE
ARG DEPS_SHA256

# umbra's release preset, installed into /out, the tree of /opt/umbra: the
# binaries find their libraries through RUNPATH=$ORIGIN/../lib, so the tree
# works from any prefix. Only umbra and the GPU module are built, on both
# architectures (docs/adr/0062-gpu-devices-on-both-architectures.md): the
# install takes nothing else. The GPU module links the CUDA runtime
# statically; the driver and the OptiX runtime come from the host. The build
# tree lives in the source mount and is discarded with it. The installed
# umbra then prints its bash completion into /completions, since the image
# has no shell to run it.
FROM ${DEPS_IMAGE}@sha256:${DEPS_SHA256} AS build
ARG UMBRA_COMMIT=""
SHELL ["/bin/bash", "-o", "errexit", "-o", "nounset", "-o", "pipefail", "-c"]
WORKDIR /src
RUN --mount=type=bind,target=/src,rw \
  cmake --preset release; \
  cmake --build --preset release --target umbra umbra_device_gpu_backend; \
  cmake --install build/release --prefix /out; \
  install -d /completions; \
  /out/bin/umbra completion bash >/completions/umbra

# The Ubuntu libraries of the tree and their copyright files, cut by Chisel
# into /rootfs. The release of the slices, canonical/chisel-releases at a
# pinned commit of its branch for the deps image's Ubuntu release, gets our
# slices of docker/chisel/slices/ for the packages it does not slice yet. Its
# chisel.yaml must name the deps image's release, so the libraries are those
# the tree was built against. Chisel is the release for the architecture of
# the build, and cuts the packages of that architecture. Every download is
# verified by SHA-256 (the release of Chisel publishes a SHA-384 only).
FROM ${DEPS_IMAGE}@sha256:${DEPS_SHA256} AS chisel
ARG TARGETARCH
ARG CHISEL_VERSION=1.5.1
ARG CHISEL_SHA256_AMD64=caa1f84ef144c3311d95ee464c1b72dd237e99055a8c58b791a5591abd42d9a1
ARG CHISEL_SHA256_ARM64=081cd2fb438f735cc79a0e6310ffe43f3a06abb312027a7e4b59afa7a2399769
ARG CHISEL_RELEASES_COMMIT=660fe6b93063ce85286fb51f759cc55ddf24d9a1
ARG CHISEL_RELEASES_SHA256=83e24785e902c14fed2aac3b7829240a964269806ff608eac401816bc86913aa
ARG DEBIAN_FRONTEND=noninteractive
SHELL ["/bin/bash", "-o", "errexit", "-o", "nounset", "-o", "pipefail", "-c"]
WORKDIR /tmp/chisel
# The deps image has no curl: this stage, which the release image leaves
# behind, installs it to download Chisel and its slices.
RUN apt-get update \
  && apt-get install -y --no-install-recommends ca-certificates curl \
  && rm -rf /var/lib/apt/lists/*
RUN case "${TARGETARCH}" in \
    amd64) readonly CHISEL_SHA256="${CHISEL_SHA256_AMD64}" ;; \
    arm64) readonly CHISEL_SHA256="${CHISEL_SHA256_ARM64}" ;; \
    *) echo "unsupported TARGETARCH: ${TARGETARCH}" >&2; exit 1 ;; \
  esac; \
  readonly GITHUB=https://github.com/canonical; \
  readonly RELEASE="${GITHUB}/chisel/releases/download/v${CHISEL_VERSION}"; \
  curl -fsSLo chisel.tar.gz \
    "${RELEASE}/chisel_v${CHISEL_VERSION}_linux_${TARGETARCH}.tar.gz"; \
  echo "${CHISEL_SHA256}  chisel.tar.gz" | sha256sum -c -; \
  curl -fsSLo chisel-releases.tar.gz \
    "${GITHUB}/chisel-releases/archive/${CHISEL_RELEASES_COMMIT}.tar.gz"; \
  echo "${CHISEL_RELEASES_SHA256}  chisel-releases.tar.gz" | sha256sum -c -; \
  tar -xzf chisel.tar.gz chisel; \
  install -d /chisel-releases; \
  tar -xzf chisel-releases.tar.gz -C /chisel-releases --strip-components=1
# The slices: base-files gives the directory tree, /etc/os-release and the
# manifest, libc6 glibc; libedit2, libxml2-16, zlib1g and libzstd1 are what
# libLLVM links; the others are the C libraries of the dependencies (see
# third_party/versions.md) and those they link. Each slice brings the
# copyright slice of its package. The packages and slices are the same on
# amd64 and arm64: the slices name the libraries by /usr/lib/*-linux-*/, which
# is x86_64-linux-gnu on one and aarch64-linux-gnu on the other. The user and
# group files are ours, without a shell for either.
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
    libc6_libs \
    libbrotli1_libs libbsd0_libs libbz2-1.0_libs libdeflate0_libs \
    libedit2_libs libexpat1_libs libfreetype6_libs libgif7_libs \
    libjpeg-turbo8_libs libmd0_libs libminizip-ng4t64_libs \
    libopenjp2-7_libs libpng16-16t64_libs libsharpyuv0_libs \
    libtinfo6_libs libwebp7_libs libwebpdemux2_libs libwebpmux3_libs \
    libxml2-16_libs libzstd1_libs zlib1g_libs; \
  printf '%s\n' 'root:x:0:0:root:/root:/usr/sbin/nologin' \
    'umbra:x:65532:65532:umbra:/home/umbra:/usr/sbin/nologin' \
    >/rootfs/etc/passwd; \
  printf '%s\n' 'root:x:0:' 'umbra:x:65532:' >/rootfs/etc/group; \
  install -d -o 65532 -g 65532 -m 0755 /rootfs/home/umbra /rootfs/work

FROM scratch AS release
COPY --from=chisel /rootfs/ /
COPY --from=build /out/ /opt/umbra/
COPY --from=build /completions/umbra /usr/share/bash-completion/completions/
# umbra requires it: OpenUSD names native instance prototypes alike in every
# process only with it (Determinism in docs/architecture.md). The second
# silences the banner OpenUSD prints at every start for a setting the
# environment overrides, the first included.
ENV USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1 \
    TF_ENV_SETTING_ALERTS_ENABLED=0
USER 65532:65532
WORKDIR /work
ENTRYPOINT ["/opt/umbra/bin/umbra"]
CMD ["--help"]
