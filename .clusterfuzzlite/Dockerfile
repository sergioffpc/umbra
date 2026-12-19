# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The image ClusterFuzzLite builds the fuzz targets of umbra's own parsers in
# (fuzz/), with .clusterfuzzlite/build.sh, which runs python3 -m forge fuzz
# --oss-fuzz; the fuzz workflow (.github/workflows/fuzz.yml) runs it.
#
# It is OSS-Fuzz's base-builder, not umbra's toolchain image. The batch and
# pruning runs fuzz the targets in ClusterFuzzLite's runner image, OSS-Fuzz's
# base-runner (Ubuntu 20.04), and the other runs on the CI runner, whose C
# library is newer. So they must link against base-runner's C library; the
# builder's clang, libc++ and libFuzzer are built for it. umbra's toolchain
# image is Ubuntu 26.04, whose C library is newer than base-runner's, and a
# private package. The targets need only Imath, mjansson/mdns and the
# header-only OpenQMC, which forge builds from the commits of their
# submodules, the sources of OpenUSD's IES parser, which the targets compile
# from its submodule, and CMake 4.2, which
# umbra's CMakeLists.txt requires and the builder's CMake predates. forge
# runs on the builder's Python, 3.11, so what fuzz --oss-fuzz imports keeps
# to Python 3.11.
#
# Built by ClusterFuzzLite from the repository root, as its context.

FROM gcr.io/oss-fuzz-base/base-builder:v1@sha256:036f688603a7b11d4128d130af99beb83f492b791ff874d8567982e6e6b01601
ARG CMAKE_VERSION=4.2.3
ARG CMAKE_SHA256=5bb505d5e0cca0480a330f7f27ccf52c2b8b5214c5bba97df08899f5ef650c23
SHELL ["/bin/bash", "-o", "errexit", "-o", "nounset", "-o", "pipefail", "-c"]

# Kitware's CMake release, verified by SHA256, ahead of the builder's on
# PATH.
RUN readonly ARCHIVE="cmake-${CMAKE_VERSION}-linux-x86_64"; \
  curl -fsSLo /tmp/cmake.tar.gz \
    "https://github.com/Kitware/CMake/releases/download/v${CMAKE_VERSION}/\
${ARCHIVE}.tar.gz"; \
  echo "${CMAKE_SHA256}  /tmp/cmake.tar.gz" | sha256sum -c -; \
  mkdir /opt/cmake; \
  tar -xzf /tmp/cmake.tar.gz -C /opt/cmake --strip-components=1; \
  rm /tmp/cmake.tar.gz
ENV PATH="/opt/cmake/bin:${PATH}"

# The repository, and the sources of the targets' dependencies at the
# commits its submodules record, copied out of it to SRC/deps: the build
# mounts its own checkout of the repository, without submodules, over
# SRC/umbra.
COPY . "${SRC}/umbra"
RUN git -C "${SRC}/umbra" submodule update --init --depth 1 \
    third_party/Imath third_party/mdns third_party/openqmc \
    third_party/OpenUSD; \
  mkdir "${SRC}/deps"; \
  cp -r "${SRC}/umbra/third_party/Imath" "${SRC}/umbra/third_party/mdns" \
    "${SRC}/umbra/third_party/openqmc" "${SRC}/umbra/third_party/OpenUSD" \
    "${SRC}/deps/"
WORKDIR ${SRC}/umbra
COPY .clusterfuzzlite/build.sh "${SRC}/"
