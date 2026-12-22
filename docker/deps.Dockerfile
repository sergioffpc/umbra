# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# umbra-deps: the toolchain image plus the third-party libraries built by the
# dependency build (layer "deps"), the sources they were built from and a static
# clangd index of those sources. Everything lives under /opt/umbra:
#
#   include/, lib/, lib/cmake/  the libraries; CMAKE_PREFIX_PATH points here
#   lib/pkgconfig/              their .pc files; PKG_CONFIG_PATH points here
#   tsan/                       oneTBB and Embree instrumented with
#                               ThreadSanitizer, for the tsan preset
#   src/                        the dependency build and, in src/<dependency>/,
#                               the (patched) sources, kept for navigation and
#                               for the license texts umbra's install ships,
#                               and FFmpeg's source, which it ships too
#   share/clangd/deps.idx       clangd index of src/, with absolute paths
#                               under /opt/umbra/src (for an External index)
#
# The dependencies with GPU backends build against the NVIDIA development
# stack the toolchain image carries under /opt/cuda, and Open Image Denoise's
# CPU device with its ISPC. Like the toolchain image, this image is a private
# package.
#
# Like the toolchain image, it is built natively for linux/amd64 and for
# linux/arm64 (docs/adr/0029-linux-arm64-is-a-native-target.md): the
# dependency build compiles every layer for the processor it runs on, with
# the same GPU backends on both
# (docs/adr/0062-gpu-devices-on-both-architectures.md).
#
# The image also carries tev, the HDR image viewer, in /opt/tev, on PATH: a
# tool umbra does not use, taken prebuilt from its release for the target's
# architecture (docs/adr/0018-prebuilt-tools-of-the-deps-image.md).
#
# Build from the repository root with the layer's submodules checked out, on a
# host of the target architecture, on top of the toolchain image whose tag the
# deps layer hash includes (its manifest list gives the image of the host):
#   docker buildx build -f docker/deps.Dockerfile \
#     --build-arg TOOLCHAIN_IMAGE=ghcr.io/<owner>/umbra-toolchain:<tag> \
#     --build-arg TOOLCHAIN_SHA256=<digest> .
#
# The toolchain image is pinned by the SHA-256 digest of its manifest list as
# well as named by its tag: the digest, which the deps workflow resolves from
# the registry, is what the build pulls, the image of the host's architecture
# from the list.

ARG TOOLCHAIN_IMAGE
ARG TOOLCHAIN_SHA256

# The dependency build runs from its copy under the prefix, so the compile
# databases and the clangd index point at the sources that stay in the image.
# The dependencies of the dependencies are Ubuntu packages, not submodules:
# their -dev packages are installed here, their runtime packages in the final
# stage (see third_party/versions.md). So are the tools of the builds that are
# not CMake's: make runs FFmpeg's and libsodium's, and nasm assembles the
# SIMD kernels of libaom and FFmpeg. They stay in this stage only.
# pkg-config, which finds libaom for FFmpeg's configure, comes from the
# toolchain image.
#
# Every compiler runs through ccache, whose cache is the BuildKit cache mount
# below: the deps workflow loads it before the build and saves it after, so a
# build recompiles only the files whose source, flags or compiler changed.
# The paths of the build are fixed, and ccache hashes the compiler's content,
# so a hit is a file compiled the same way. ccache comes from the toolchain
# image, as the compiler launcher of every build made on it.
FROM ${TOOLCHAIN_IMAGE}@sha256:${TOOLCHAIN_SHA256} AS build
ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update \
  && apt-get install -y --no-install-recommends \
    libhwloc-dev libdeflate-dev libzstd-dev \
    libexpat1-dev zlib1g-dev libminizip-ng-dev \
    libjpeg-turbo8-dev libpng-dev libwebp-dev libgif-dev libopenjp2-7-dev \
    libfreetype-dev flex bison make nasm \
  && rm -rf /var/lib/apt/lists/*
ENV CCACHE_DIR=/var/cache/ccache \
    CCACHE_MAXSIZE=5G \
    CCACHE_COMPILERCHECK=content
COPY third_party/ /opt/umbra/src/
RUN --mount=type=cache,id=umbra-deps-ccache,target=/var/cache/ccache,sharing=locked \
  ccache --zero-stats \
  && cmake -S /opt/umbra/src -B /tmp/dependency-build -G Ninja \
    -DUMBRA_LAYER=deps \
    -DCMAKE_INSTALL_PREFIX=/opt/umbra \
  && cmake --build /tmp/dependency-build --target layer-deps \
  && ccache --show-stats

# tev's Linux release is an AppImage per architecture, tev.appimage for
# x86-64 and tev-arm.appimage for aarch64, each verified by its SHA256 and
# unpacked here without FUSE; the AppImage runs to unpack itself, so it must
# be the target's. Its executable finds the libraries the AppImage bundles in
# ../lib; the window libraries come from Ubuntu, in the final stage.
FROM ${TOOLCHAIN_IMAGE}@sha256:${TOOLCHAIN_SHA256} AS tev
ARG DEBIAN_FRONTEND=noninteractive
ARG TARGETARCH
ARG TEV_VERSION=2.14.0
ARG TEV_SHA256_AMD64=a7d4147c2984b93c135ac2559422cb1f80310cf971b07056320e8fbbd63fdf82
ARG TEV_SHA256_ARM64=df50480fda7019c1d2178ae32060d9ea5bb5f57129406eb0f832eb69baa2ef83
SHELL ["/bin/bash", "-o", "errexit", "-o", "nounset", "-o", "pipefail", "-c"]
RUN apt-get update \
  && apt-get install -y --no-install-recommends ca-certificates curl \
  && rm -rf /var/lib/apt/lists/*
RUN case "${TARGETARCH}" in \
    amd64) readonly APPIMAGE=tev.appimage SHA256="${TEV_SHA256_AMD64}" ;; \
    arm64) readonly APPIMAGE=tev-arm.appimage SHA256="${TEV_SHA256_ARM64}" ;; \
    *) echo "unsupported TARGETARCH: ${TARGETARCH}" >&2; exit 1 ;; \
  esac; \
  curl -fsSLo /tmp/tev.appimage \
    "https://github.com/Tom94/tev/releases/download/v${TEV_VERSION}/${APPIMAGE}"; \
  echo "${SHA256}  /tmp/tev.appimage" | sha256sum -c -; \
  chmod +x /tmp/tev.appimage; \
  cd /tmp; \
  ./tev.appimage --appimage-extract >/dev/null; \
  install -d /opt/tev; \
  cp -a /tmp/squashfs-root/usr/. /opt/tev/; \
  rm -rf /tmp/tev.appimage /tmp/squashfs-root

FROM ${TOOLCHAIN_IMAGE}@sha256:${TOOLCHAIN_SHA256} AS deps
ARG DEBIAN_FRONTEND=noninteractive
# The libraries the deps load at run time, and tev's window, grouped by
# what needs them.
RUN apt-get update \
  && apt-get install -y --no-install-recommends \
    # hwloc: oneTBB's libtbbbind, for NUMA-aware task arenas.
    libhwloc15 \
    # libdeflate and zstd: OpenEXR's ZIP and ZSTD compression, libdeflate
    # also Ptex's. expat, zlib and minizip-ng: OpenColorIO's CLF/CTF files
    # and .ocioz archives.
    libdeflate0 libzstd1 libexpat1 zlib1g libminizip-ng4t64 \
    # zlib and zstd: OpenVDB's grid compression; their -dev packages too,
    # since FindOpenVDB.cmake, through which umbra finds OpenVDB, finds them
    # for its own targets.
    zlib1g-dev libzstd-dev \
    # libjpeg-turbo, libpng, libwebp, giflib, OpenJPEG and FreeType:
    # OpenImageIO's JPEG, PNG, WebP, GIF and JPEG 2000 formats and its text
    # rendering; libjpeg, libwebp and zstd also libtiff's codecs.
    libjpeg-turbo8 libpng16-16t64 libwebp7 libwebpdemux2 libwebpmux3 \
    libgif7 libopenjp2-7 libfreetype6 \
    # The X11, Wayland, xkbcommon and OpenGL libraries: tev's window, most
    # of which its GLFW loads at run time, and its clipboard.
    libx11-6 libx11-xcb1 libxcb1 libxrandr2 libxinerama1 libxcursor1 libxi6 \
    libxext6 libxrender1 libxkbcommon0 libwayland-client0 libwayland-cursor0 \
    libwayland-egl1 libgl1 libegl1 \
    # Mesa: draws tev's window where the NVIDIA driver's OpenGL is not
    # mounted.
    libgl1-mesa-dri libglx-mesa0 libegl-mesa0 \
    # libdecor and its cairo plugin: the title bar of tev's window on
    # Wayland, which a compositor such as GNOME's leaves to the window, and
    # which GLFW draws through libdecor when it finds it. The DMZ cursor
    # theme: the cursors tev's window asks for.
    libdecor-0-0 libdecor-0-plugin-1-cairo dmz-cursor-theme \
    # xauth: the Dev Containers extension forwards the host's X11 display
    # and copies its MIT-MAGIC-COOKIE into ~/.Xauthority only when xauth is
    # installed, and without the cookie the host's X server refuses tev.
    # xclip: the clipboard of the programs run in the terminal, such as
    # Claude Code, on that same display.
    xauth xclip \
  && rm -rf /var/lib/apt/lists/*
COPY --from=build /opt/umbra/ /opt/umbra/
COPY --from=tev /opt/tev/ /opt/tev/
# umbra requires USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1: OpenUSD names
# native instance prototypes alike in every process only with it, and reads
# it as its libraries load (Determinism in docs/architecture.md).
# TF_ENV_SETTING_ALERTS_ENABLED=0 silences the banner OpenUSD prints at every
# start for a setting the environment overrides, that one included.
ENV CMAKE_PREFIX_PATH=/opt/umbra \
    PKG_CONFIG_PATH=/opt/umbra/lib/pkgconfig \
    PATH=${PATH}:/opt/tev/bin \
    USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1 \
    TF_ENV_SETTING_ALERTS_ENABLED=0

# The devcontainer's non-root user. It takes uid/gid 1000 from Ubuntu's
# default user, which the devcontainer maps the host user onto (podman
# keep-id). The directories mounted as named volumes exist here, owned by dev,
# so that a new volume starts out owned by dev too. CI keeps running as root.
RUN userdel --remove ubuntu \
  && useradd --create-home --uid 1000 --user-group --shell /bin/bash dev \
  && install -d -o dev -g dev \
    /home/dev/.claude /home/dev/.config /home/dev/.config/gh
