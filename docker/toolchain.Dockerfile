# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# umbra-toolchain: Ubuntu 26.04 with LLVM 23 built from the llvm-project
# submodule by the dependency build (layer "toolchain"), ISPC and the NVIDIA
# development stack, plus the C-ABI libraries and build tools that come from
# Ubuntu, git, git-lfs and ssh-keygen (for SSH commit signing), release tools
# (git-cliff, git-flow-next), the lint tools (actionlint, shellcheck, the
# ctcache result cache of clang-tidy and the Python lint and format tools),
# scc, which counts the lines of the sources, and Linux perf.
#
# nvcc, ptxas, libnvvm, the CUDA headers and the OptiX headers are not
# redistributable, so this image, and the deps image built on it, are
# private packages.
#
# The image is built natively for linux/amd64 and for linux/arm64
# (docs/adr/0029-linux-arm64-is-a-native-target.md), never emulated: each
# prebuilt download is the release archive of the target's architecture,
# chosen by BuildKit's TARGETARCH (amd64 or arm64) and pinned by its own
# SHA-256 (docs/adr/0018-prebuilt-tools-of-the-deps-image.md). Both carry
# the NVIDIA development stack under /opt/cuda
# (docs/adr/0062-gpu-devices-on-both-architectures.md).
#
# Build from the repository root with the submodules checked out, on a host
# of the target architecture:
#   docker buildx build -f docker/toolchain.Dockerfile .
#
# The LLVM build tree lives in the cache mount "umbra-toolchain-build" so that
# an interrupted build resumes; the deps workflow persists it between runs.

# Ubuntu, pinned by the digest of its multi-platform image index: every stage
# starts from this one, and BuildKit pulls the image of the target's
# architecture from the index. Dependabot moves the digest when Docker Hub
# republishes the tag, and the release stays a deliberate change of the tag.
FROM ubuntu:26.04@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd AS base

# Release binaries of git-cliff, git-flow-next, actionlint, shellcheck and scc
# for the target's architecture, verified by SHA256. All five are statically
# linked and need no GCC runtime (for git-cliff that is the musl build).
# actionlint runs shellcheck on the workflows' scripts when it is on PATH.
# With them, the client of ctcache (Python, standard library only in its local
# mode) from its source release, also verified by SHA256, through which
# checks.lint runs clang-tidy; it is the same on every architecture.
#
# Each archive's SHA256 is an ARG <TOOL>_SHA256_<ARCH>, ARCH the TARGETARCH in
# upper case; sha256 TOOL reads the one of the target. The releases name the
# architectures in two ways: as Docker does (amd64, arm64), and as the kernel
# does (x86_64, aarch64), which is MACHINE below. scc mixes the two:
# x86_64 and arm64, which is SCC_ARCH.
FROM base AS build
ARG DEBIAN_FRONTEND=noninteractive
ARG TARGETARCH
ARG GIT_CLIFF_VERSION=2.14.2
ARG GIT_CLIFF_SHA256_AMD64=fa21e2fc70046fcfd0e43e5e4613873ab799aff3d9dc8559c00d31b270e417d0
ARG GIT_CLIFF_SHA256_ARM64=4be21b21ec9699af4d330b224aeba8a41d41d8f5b351ca2da8a9ea2bdc36380f
ARG GIT_FLOW_NEXT_VERSION=2.1.0
ARG GIT_FLOW_NEXT_SHA256_AMD64=e335b5818f2b2f820c17844c194030d0db78f3cdfa9bb999fcb9ce092ba9ecd2
ARG GIT_FLOW_NEXT_SHA256_ARM64=aea866eb7f9287aedf65795251ef3f556b4c7b677d3aa201f2089ec8ee4166eb
ARG ACTIONLINT_VERSION=1.7.12
ARG ACTIONLINT_SHA256_AMD64=8aca8db96f1b94770f1b0d72b6dddcb1ebb8123cb3712530b08cc387b349a3d8
ARG ACTIONLINT_SHA256_ARM64=325e971b6ba9bfa504672e29be93c24981eeb1c07576d730e9f7c8805afff0c6
ARG SHELLCHECK_VERSION=0.12.0
ARG SHELLCHECK_SHA256_AMD64=28827970d4166f58329182a0593f506ea54b40e34f18414ff43392baff9dc754
ARG SHELLCHECK_SHA256_ARM64=ce1d8583a588c1065afc6808ee2d80746d463228323281e625300b3c5df35491
ARG SCC_VERSION=4.1.0
ARG SCC_SHA256_AMD64=c7328436d3027f4357d3d7853f7dc3ac2bbcb4ca08f1adad91a27c593884079b
ARG SCC_SHA256_ARM64=6e0d2a1f8d3540ba7df185477dec40bb7340f1b214bfd303147de5cad2bd7b8b
ARG CTCACHE_VERSION=1.2.0
ARG CTCACHE_SHA256=8a5423bf81599f4613c771b144dbbad1125af86eac622fc0d500f8dc1105a16b
SHELL ["/bin/bash", "-o", "errexit", "-o", "nounset", "-o", "pipefail", "-c"]
RUN apt-get update \
  && apt-get install -y --no-install-recommends ca-certificates curl xz-utils \
  && rm -rf /var/lib/apt/lists/*
WORKDIR /tmp/tools
# fetch FILE URL SHA256 downloads URL to FILE and verifies it.
RUN readonly GITHUB=https://github.com; \
  case "${TARGETARCH}" in \
    amd64) readonly MACHINE=x86_64 SCC_ARCH=x86_64 ;; \
    arm64) readonly MACHINE=aarch64 SCC_ARCH=arm64 ;; \
    *) echo "unsupported TARGETARCH: ${TARGETARCH}" >&2; exit 1 ;; \
  esac; \
  sha256() { \
    local name="${1}_SHA256_${TARGETARCH^^}"; \
    echo "${!name}"; \
  }; \
  fetch() { \
    local file="$1" url="$2" sha256="$3"; \
    curl -fsSLo "${file}" "${url}"; \
    echo "${sha256}  ${file}" | sha256sum -c -; \
  }; \
  fetch git-cliff.tar.gz \
    "${GITHUB}/orhun/git-cliff/releases/download/v${GIT_CLIFF_VERSION}/\
git-cliff-${GIT_CLIFF_VERSION}-${MACHINE}-unknown-linux-musl.tar.gz" \
    "$(sha256 GIT_CLIFF)"; \
  fetch git-flow-next.tar.gz \
    "${GITHUB}/gittower/git-flow-next/releases/download/\
v${GIT_FLOW_NEXT_VERSION}/\
git-flow-next-v${GIT_FLOW_NEXT_VERSION}-linux-${TARGETARCH}.tar.gz" \
    "$(sha256 GIT_FLOW_NEXT)"; \
  fetch actionlint.tar.gz \
    "${GITHUB}/rhysd/actionlint/releases/download/v${ACTIONLINT_VERSION}/\
actionlint_${ACTIONLINT_VERSION}_linux_${TARGETARCH}.tar.gz" \
    "$(sha256 ACTIONLINT)"; \
  fetch shellcheck.tar.xz \
    "${GITHUB}/koalaman/shellcheck/releases/download/v${SHELLCHECK_VERSION}/\
shellcheck-v${SHELLCHECK_VERSION}.linux.${MACHINE}.tar.xz" \
    "$(sha256 SHELLCHECK)"; \
  fetch scc.tar.gz \
    "${GITHUB}/boyter/scc/releases/download/v${SCC_VERSION}/\
scc_Linux_${SCC_ARCH}.tar.gz" \
    "$(sha256 SCC)"; \
  fetch ctcache.tar.gz \
    "${GITHUB}/matus-chochlik/ctcache/archive/refs/tags/\
${CTCACHE_VERSION}.tar.gz" \
    "${CTCACHE_SHA256}"; \
  tar -xzf git-cliff.tar.gz; \
  tar -xzf git-flow-next.tar.gz; \
  tar -xzf actionlint.tar.gz; \
  tar -xJf shellcheck.tar.xz; \
  install -d scc; \
  tar -xzf scc.tar.gz -C scc; \
  tar -xzf ctcache.tar.gz; \
  install -D -m 0755 "git-cliff-${GIT_CLIFF_VERSION}/git-cliff" \
    /out/bin/git-cliff; \
  install -D -m 0755 git-flow /out/bin/git-flow; \
  install -D -m 0755 actionlint /out/bin/actionlint; \
  install -D -m 0755 "shellcheck-v${SHELLCHECK_VERSION}/shellcheck" \
    /out/bin/shellcheck; \
  install -D -m 0755 scc/scc /out/bin/scc; \
  install -D -m 0644 \
    "ctcache-${CTCACHE_VERSION}/src/ctcache/clang_tidy_cache.py" \
    /out/ctcache/clang_tidy_cache.py; \
  install -D -m 0644 "ctcache-${CTCACHE_VERSION}/LICENSE" \
    /out/ctcache/LICENSE

# Stage 1 compiler (apt.llvm.org clang) and the dependency build run. Discarded.
FROM base AS llvm
ARG DEBIAN_FRONTEND=noninteractive
ARG STAGE1_LLVM_MAJOR=23
SHELL ["/bin/bash", "-o", "errexit", "-o", "nounset", "-o", "pipefail", "-c"]
RUN readonly KEY=/etc/apt/keyrings/apt.llvm.org.asc; \
  apt-get update; \
  apt-get install -y --no-install-recommends ca-certificates curl; \
  install -d -m 0755 /etc/apt/keyrings; \
  curl -fsSLo "${KEY}" https://apt.llvm.org/llvm-snapshot.gpg.key; \
  source /etc/os-release; \
  readonly SUITE="llvm-toolchain-${VERSION_CODENAME}-${STAGE1_LLVM_MAJOR}"; \
  echo "deb [signed-by=${KEY}]" \
    "http://apt.llvm.org/${VERSION_CODENAME}/ ${SUITE} main" \
    >/etc/apt/sources.list.d/apt.llvm.org.list; \
  apt-get update; \
  apt-get install -y --no-install-recommends \
    "clang-${STAGE1_LLVM_MAJOR}" "lld-${STAGE1_LLVM_MAJOR}" \
    "llvm-${STAGE1_LLVM_MAJOR}" \
    cmake ninja-build python3 git libc6-dev \
    zlib1g-dev libzstd-dev libedit-dev libncurses-dev liblzma-dev \
    libxml2-dev; \
  rm -rf /var/lib/apt/lists/*
ENV PATH=/usr/lib/llvm-${STAGE1_LLVM_MAJOR}/bin:${PATH} \
    CC=clang-${STAGE1_LLVM_MAJOR} \
    CXX=clang++-${STAGE1_LLVM_MAJOR}
RUN --mount=type=bind,source=third_party,target=/src/third_party,rw \
  --mount=type=cache,id=umbra-toolchain-build,target=/var/cache/umbra-build,sharing=locked \
  cmake -S /src/third_party -B /tmp/dependency-build -G Ninja \
    -DUMBRA_LAYER=toolchain \
    -DCMAKE_INSTALL_PREFIX=/usr/local \
    -DUMBRA_STAGING_DIR=/stage \
    -DUMBRA_BUILD_CACHE_DIR=/var/cache/umbra-build \
  && cmake --build /tmp/dependency-build --target layer-toolchain

# ISPC, which compiles the kernels of Open Image Denoise's CPU device, for
# x86-64 on amd64 and for aarch64 on arm64: the official release archive of
# the target's architecture, verified by its SHA256, statically linked, in
# /opt/ispc. The amd64 archive's name has no architecture.
FROM base AS ispc
ARG DEBIAN_FRONTEND=noninteractive
ARG TARGETARCH
ARG ISPC_VERSION=1.32.0
ARG ISPC_SHA256_AMD64=faf266bda2b702d68976ffd26bbd36c1ddba43424cc3c44f25b092cd1aa1f64a
ARG ISPC_SHA256_ARM64=ddb892a25ffb2f212a63c59540262556e50cc72b1b0c89bed7735d66da69626d
SHELL ["/bin/bash", "-o", "errexit", "-o", "nounset", "-o", "pipefail", "-c"]
RUN apt-get update \
  && apt-get install -y --no-install-recommends ca-certificates curl \
  && rm -rf /var/lib/apt/lists/*
# tar running as root keeps the owners the archive records; --no-same-owner
# makes the files root's, so that rootless podman, which maps only the user's
# /etc/subuid range, can pull the image (see the NVIDIA stage).
RUN case "${TARGETARCH}" in \
    amd64) readonly SUFFIX="" SHA256="${ISPC_SHA256_AMD64}" ;; \
    arm64) readonly SUFFIX=.aarch64 SHA256="${ISPC_SHA256_ARM64}" ;; \
    *) echo "unsupported TARGETARCH: ${TARGETARCH}" >&2; exit 1 ;; \
  esac; \
  readonly ARCHIVE="ispc-v${ISPC_VERSION}-linux${SUFFIX}.tar.gz"; \
  curl -fsSLo "/tmp/${ARCHIVE}" \
    "https://github.com/ispc/ispc/releases/download/v${ISPC_VERSION}/${ARCHIVE}"; \
  echo "${SHA256}  /tmp/${ARCHIVE}" | sha256sum -c -; \
  install -d /opt/ispc; \
  tar -xzf "/tmp/${ARCHIVE}" -C /opt/ispc --strip-components=1 \
    --no-same-owner; \
  rm "/tmp/${ARCHIVE}"

# Python lint and format tools, pinned with hashes in docker/python-tools.txt.
FROM base AS python
ARG DEBIAN_FRONTEND=noninteractive
SHELL ["/bin/bash", "-o", "errexit", "-o", "nounset", "-o", "pipefail", "-c"]
RUN apt-get update \
  && apt-get install -y --no-install-recommends python3 python3-venv \
  && rm -rf /var/lib/apt/lists/*
RUN --mount=type=bind,source=docker/python-tools.txt,target=/tmp/python-tools.txt \
  python3 -m venv /opt/python-tools \
  && /opt/python-tools/bin/pip install --no-cache-dir \
    --disable-pip-version-check --require-hashes --only-binary :all: \
    -r /tmp/python-tools.txt

# The NVIDIA development stack: prebuilt downloads only, each pinned by version
# and SHA-256, nothing compiled. The CUDA components are NVIDIA's redist
# archives (versions and hashes from redistrib_<CUDA_VERSION>.json); the OptiX
# headers are the release archive of NVIDIA/optix-dev, and the OptiX Toolkit's
# shader utilities that of NVIDIA/optix-toolkit. Layout:
#
#   /opt/cuda                  nvcc, crt, libnvvm, cudart and CCCL (bin/,
#                              include/, lib/, nvvm/); CUDAToolkit_ROOT
#   /opt/cuda/bin              also cuobjdump and nvdisasm, to inspect the
#                              SASS and PTX in a binary, cuda-gdb, to debug
#                              kernels, and compute-sanitizer
#                              (/opt/cuda/compute-sanitizer), the memcheck,
#                              initcheck, racecheck and synccheck tools;
#                              cuda-gdb is GPL-3.0-or-later, and its source
#                              stays in extras/, as NVIDIA ships it
#   /opt/cuda/include          also the cuRAND headers alone, without its
#                              libraries: clang's CUDA runtime wrapper includes
#                              curand_mtgp32_kernel.h, so OSL's shadeops, which
#                              clang compiles to NVPTX, need them
#   /opt/cuda/optix/include    the OptiX headers; OptiX_INSTALL_DIR
#   /opt/cuda/optix-toolkit    the OptiX Toolkit's ShaderUtil: its headers
#                              (include/OptiXToolkit/ShaderUtil/), which GPU
#                              code calls (ADR 0091), and its license
#                              (LICENSE.txt), which the install of umbra ships
#
# The debugger and the sanitizer need a GPU, so only a GPU host uses them. The
# Nsight profilers are developer-only tools, so they stay out of this image,
# which CI pulls too.
#
# Since CUDA 13.4 the toolkit carries no driver: the driver (libcuda.so.1) and
# the OptiX runtime come from the host. nvcc compiles device code only, with
# clang as host compiler (see cmake/UmbraCuda.cmake).
#
# The archives are those of the target's architecture, as NVIDIA's redist
# names them: linux-x86_64 on amd64, and linux-sbsa on arm64, the build for
# Arm servers (Server Base System Architecture), which takes a PCIe GPU. A
# component has one version on both, and an ARG <COMPONENT>_SHA256_<ARCH>
# per architecture, as the tools above. The OptiX headers and the OptiX
# Toolkit are the same on both.
FROM base AS nvidia
ARG TARGETARCH
ARG CUDA_VERSION=13.5.1
ARG CUDA_NVCC_VERSION=13.5.79
ARG CUDA_NVCC_SHA256_AMD64=76d11137cd996c32fbc81e6100625767101d6134a7f0a8d53ed6cbe8cb92b98d
ARG CUDA_NVCC_SHA256_ARM64=604d9e5eaaa0b6e299a7a34ea7ab12ef96a13d93ad0328c4c1c40d8457a04028
ARG CUDA_CRT_VERSION=13.5.79
ARG CUDA_CRT_SHA256_AMD64=4112b29757a19e88b2a3e580575f067b16e2699d331b4323967ee1951bc7be5c
ARG CUDA_CRT_SHA256_ARM64=8fbdf0f620f8a899afb39f4b6f246f4c27e68cdf1c6658fade3e019fe29ffb82
ARG LIBNVVM_VERSION=13.5.79
ARG LIBNVVM_SHA256_AMD64=00f710d7596767458b8fb40ed184d7649ec6861e88666cd96288b5daa46ec130
ARG LIBNVVM_SHA256_ARM64=57c0e48c681259a15d28dbb9c7693e5ffa119f3e19db1eb590f1a9c2e2bf0fac
ARG CUDA_CUDART_VERSION=13.5.76
ARG CUDA_CUDART_SHA256_AMD64=f1d6e5fa74d91c7c18ebeeb13d0067530ad288b6b173b643167a97b8870a3826
ARG CUDA_CUDART_SHA256_ARM64=42f1947f492108f78810b4e8c02cab1325724f5739218f2f5406f0a036992c88
ARG CUDA_CUOBJDUMP_VERSION=13.5.76
ARG CUDA_CUOBJDUMP_SHA256_AMD64=f99aec216ff53cf22a0bee107dc990589274f5c315fd99e79ac8d72967bf0a7b
ARG CUDA_CUOBJDUMP_SHA256_ARM64=c4434b280912e8a7e921acce67d2808e3afe37e5f641844c96fd1e9a90726ba2
ARG CUDA_NVDISASM_VERSION=13.5.76
ARG CUDA_NVDISASM_SHA256_AMD64=109cec9ca8341cccfab4c02310bcc5dd715a7f397dd37ab8c90bbef01f01231b
ARG CUDA_NVDISASM_SHA256_ARM64=6c080df93455076dce3394b80db27082519d7c53e8cd6c524795fb5dba83db7e
ARG CUDA_SANITIZER_API_VERSION=13.5.76
ARG CUDA_SANITIZER_API_SHA256_AMD64=4309177d99a9a925e7b759a2f17b965e701c44c249f2a48b3bdebac416f143b1
ARG CUDA_SANITIZER_API_SHA256_ARM64=ec739f33663bad96bb8d5cdf2c2473b32ffb2ab314b7b440fcdc09d33f9609c8
ARG CUDA_GDB_VERSION=13.5.76
ARG CUDA_GDB_SHA256_AMD64=e5b29fa43ae47ff5b13f23b8924fca450d5848257d778517e286e0c7ffb3bd21
ARG CUDA_GDB_SHA256_ARM64=3e71ff72e3fa9049201afd1d2e5a7ca8fda164bec521e85f7b219ac0f8f4ddc4
ARG LIBCURAND_VERSION=10.4.5.76
ARG LIBCURAND_SHA256_AMD64=a0032471a9f3ea7b8c04b29c4666fb0e6c4139198334c5ba15943a86806d15cc
ARG LIBCURAND_SHA256_ARM64=1a06c1aee1ea6421698917274337a2819eb61c567cf646088464891bea3e872b
ARG CCCL_VERSION=13.3.5.0.6
ARG CCCL_SHA256_AMD64=5139f641e72df6b0c64ee9e68cabaeafa9a5e36a4b1f7d370a1dc0dac62dd72f
ARG CCCL_SHA256_ARM64=c308969d8ad6de704c3f8be9ccf5ff2c9b40dd6e23b43b6e4057d255779d5ada
ARG OPTIX_VERSION=9.1.0
ARG OPTIX_SHA256=3a29b2254107fdfbb5e6bbad3ec154dd682149121f61e9c406607ac7b52a6ba6
ARG OPTIX_TOOLKIT_VERSION=1.3.0
ARG OPTIX_TOOLKIT_SHA256=ffd28eeb8db13610957f1eb37e335a9ef356b8d6dea98023dc5c605638203308
ARG DEBIAN_FRONTEND=noninteractive
SHELL ["/bin/bash", "-o", "errexit", "-o", "nounset", "-o", "pipefail", "-c"]
RUN apt-get update \
  && apt-get install -y --no-install-recommends ca-certificates curl xz-utils \
  && rm -rf /var/lib/apt/lists/*
WORKDIR /tmp/nvidia
# fetch COMPONENT VERSION ARG downloads the redist archive of a CUDA
# component for the target to COMPONENT.tar.xz and verifies it against the
# SHA-256 of ARG_SHA256_<ARCH>.
#
# NVIDIA's archives record the UID and GID of NVIDIA's build user
# (717200024), and tar running as root keeps the owners it reads, so those
# would reach the image. Rootless podman can only map the UIDs of the user's
# /etc/subuid range (65536 by default) and fails to pull an image with a file
# owned outside it. --no-same-owner makes every extracted file root's.
RUN readonly REDIST=https://developer.download.nvidia.com/compute/cuda/redist; \
  readonly OPTIX=https://github.com/NVIDIA/optix-dev/archive/refs/tags; \
  readonly OPTIX_TOOLKIT=https://github.com/NVIDIA/optix-toolkit/archive/refs/tags; \
  case "${TARGETARCH}" in \
    amd64) readonly PLATFORM=linux-x86_64 ;; \
    arm64) readonly PLATFORM=linux-sbsa ;; \
    *) echo "unsupported TARGETARCH: ${TARGETARCH}" >&2; exit 1 ;; \
  esac; \
  fetch() { \
    local component="$1" version="$2" name="${3}_SHA256_${TARGETARCH^^}"; \
    local archive="${component}-${PLATFORM}-${version}-archive.tar.xz"; \
    curl -fsSLo "${component}.tar.xz" \
      "${REDIST}/${component}/${PLATFORM}/${archive}"; \
    echo "${!name}  ${component}.tar.xz" | sha256sum -c -; \
  }; \
  fetch cuda_nvcc "${CUDA_NVCC_VERSION}" CUDA_NVCC; \
  fetch cuda_crt "${CUDA_CRT_VERSION}" CUDA_CRT; \
  fetch libnvvm "${LIBNVVM_VERSION}" LIBNVVM; \
  fetch cuda_cudart "${CUDA_CUDART_VERSION}" CUDA_CUDART; \
  fetch cccl "${CCCL_VERSION}" CCCL; \
  fetch cuda_cuobjdump "${CUDA_CUOBJDUMP_VERSION}" CUDA_CUOBJDUMP; \
  fetch cuda_nvdisasm "${CUDA_NVDISASM_VERSION}" CUDA_NVDISASM; \
  fetch cuda_sanitizer_api "${CUDA_SANITIZER_API_VERSION}" \
    CUDA_SANITIZER_API; \
  fetch cuda_gdb "${CUDA_GDB_VERSION}" CUDA_GDB; \
  fetch libcurand "${LIBCURAND_VERSION}" LIBCURAND; \
  curl -fsSLo optix.tar.gz "${OPTIX}/v${OPTIX_VERSION}.tar.gz"; \
  echo "${OPTIX_SHA256}  optix.tar.gz" | sha256sum -c -; \
  curl -fsSLo optix-toolkit.tar.gz \
    "${OPTIX_TOOLKIT}/v${OPTIX_TOOLKIT_VERSION}.tar.gz"; \
  echo "${OPTIX_TOOLKIT_SHA256}  optix-toolkit.tar.gz" | sha256sum -c -; \
  install -d /opt/cuda/optix /opt/cuda/optix-toolkit; \
  for component in cuda_nvcc cuda_crt libnvvm cuda_cudart cccl \
    cuda_cuobjdump cuda_nvdisasm cuda_sanitizer_api cuda_gdb; do \
    tar -xJf "${component}.tar.xz" -C /opt/cuda --strip-components=1 \
      --no-same-owner; \
  done; \
  tar -xJf libcurand.tar.xz -C /opt/cuda --strip-components=1 \
    --no-same-owner --wildcards '*/include/*'; \
  tar -xzf optix.tar.gz -C /opt/cuda/optix --strip-components=1 \
    --no-same-owner; \
  tar -xzf optix-toolkit.tar.gz -C /opt/cuda/optix-toolkit \
    --strip-components=2 --no-same-owner \
    "optix-toolkit-${OPTIX_TOOLKIT_VERSION}/ShaderUtil/include" \
    "optix-toolkit-${OPTIX_TOOLKIT_VERSION}/ShaderUtil/LICENSE.txt"; \
  rm -rf /tmp/nvidia
WORKDIR /
# nvcc links from lib64/, as in the toolkit installers; the archives use lib/.
RUN ln -s lib /opt/cuda/lib64 \
  && printf 'CUDA %s, OptiX %s, OptiX Toolkit %s\n' "${CUDA_VERSION}" \
    "${OPTIX_VERSION}" "${OPTIX_TOOLKIT_VERSION}" \
    >/opt/cuda/version.txt

# The image of every architecture.
FROM base AS toolchain
ARG DEBIAN_FRONTEND=noninteractive
SHELL ["/bin/bash", "-o", "errexit", "-o", "nounset", "-o", "pipefail", "-c"]
# Build tools and the C-ABI libraries the toolchain links (zlib, zstd, libedit,
# ncurses, lzma, libxml2). opt-viewer needs python3-yaml and python3-pygments.
# linux-perf is the sampling profiler, which also records the profiles BOLT
# (llvm-bolt, perf2bolt) optimizes with; unlike linux-tools-*, it does not
# depend on the kernel version, so it runs on any host kernel. Profiling in a
# rootless container needs the host's kernel.perf_event_paranoid at 2 or lower.
# openssh-client provides ssh-keygen, which git runs to sign commits and tags
# with gpg.format ssh (through the forwarded ssh-agent) and to verify them.
# git-lfs fetches the files a submodule keeps in Git LFS (Open Image Denoise's
# weights); its filters are set up for every repository, so that git checks
# them out and git status works in such a submodule.
# pkgconf provides pkg-config, which finds a library through its .pc file.
# FFmpeg's configure finds libaom with it, and umbra FFmpeg and libsodium.
# ccache is the compiler launcher of every build made on this image: the
# dependency build of the deps image, and umbra's own builds in CI and in the
# devcontainer, which use it when they find it.
# curl downloads the developer tools that the devcontainer installs when it is
# created (.devcontainer/post_create.py).
RUN apt-get update \
  && apt-get install -y --no-install-recommends \
    ca-certificates cmake ninja-build python3 python3-yaml python3-pygments \
    git git-lfs openssh-client ccache pkgconf curl \
    libc6-dev zlib1g libzstd1 libedit2 libncursesw6 libncurses6 liblzma5 \
    libxml2-16 linux-perf \
  && rm -rf /var/lib/apt/lists/* \
  && git lfs install --system --skip-repo
COPY --from=llvm /stage/ /
# The license of the LLVM libraries that umbra's install rules ship (libc++,
# libc++abi, libunwind and libLLVM): they take it from
# share/licenses/llvm-project/.
RUN --mount=type=bind,source=third_party/llvm-project/LICENSE.TXT,target=/tmp/LICENSE.TXT \
  install -D -m 0644 /tmp/LICENSE.TXT \
    /usr/local/share/licenses/llvm-project/LICENSE.TXT
COPY --from=build /out/bin/ /usr/local/bin/
COPY --from=build /out/ctcache/ /opt/ctcache/
COPY --from=ispc /opt/ispc/ /opt/ispc/
COPY --from=python /opt/python-tools /opt/python-tools
RUN ln -s clang /usr/local/bin/cc \
  && ln -s clang++ /usr/local/bin/c++ \
  && ldconfig
# The Python tools' venv comes last on PATH, so python3 stays the system one
# (with python3-yaml and python3-pygments for opt-viewer).
ENV PATH=/opt/ispc/bin:${PATH}:/opt/python-tools/bin \
    CC=clang \
    CXX=clang++
RUN ispc --version

# The NVIDIA development stack, its tools on PATH, and the variables through
# which CMake finds CUDA and OptiX.
COPY --from=nvidia /opt/cuda/ /opt/cuda/
ENV PATH=/opt/cuda/bin:${PATH} \
    CUDAToolkit_ROOT=/opt/cuda \
    OptiX_INSTALL_DIR=/opt/cuda/optix
RUN nvcc --version \
  && cuobjdump --version \
  && cuda-gdb --version \
  && compute-sanitizer --version
