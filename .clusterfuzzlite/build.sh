#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Builds the fuzz targets of the network parsers (tests/fuzz/) for
# ClusterFuzzLite, in its builder image (.clusterfuzzlite/Dockerfile), and
# puts each one in OUT with its seed corpus, zipped, as
# <target>_seed_corpus.zip.
#
# Imath and mjansson/mdns are built from SRC/deps, where the image put
# their submodules' sources, into WORK, with
# the builder's flags, and umbra is configured with UMBRA_FUZZ, which builds
# the targets alone. ClusterFuzzLite sets CXX, CXXFLAGS (its sanitizer and
# coverage flags, which CMake takes as CMAKE_CXX_FLAGS), LIB_FUZZING_ENGINE,
# SRC, WORK and OUT.

set -o errexit -o nounset -o pipefail

readonly UMBRA="${SRC}/umbra"
readonly DEPS="${SRC}/deps"
readonly PREFIX="${WORK}/prefix"
readonly TARGETS=(
  mdns_records_fuzzer
  cluster_connection_fuzzer
  remote_change_set_fuzzer
)

# Configures, builds and installs into PREFIX the CMake project in $1, with
# the options that follow.
install_dependency() {
  local source="$1"
  local build
  build="${WORK}/$(basename "${source}")"
  shift
  cmake -S "${source}" -B "${build}" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="${PREFIX}" "$@"
  cmake --build "${build}" --parallel "$(nproc)"
  cmake --install "${build}"
}

main() {
  install_dependency "${DEPS}/Imath" \
    -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF \
    -DIMATH_INSTALL_PKG_CONFIG=OFF
  # mdns asks for a CMake older than 3.5, whose compatibility CMake 4
  # dropped.
  install_dependency "${DEPS}/mdns" \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DMDNS_BUILD_EXAMPLE=OFF

  local build="${WORK}/umbra"
  cmake -S "${UMBRA}" -B "${build}" -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_PREFIX_PATH="${PREFIX}" -DUMBRA_FUZZ=ON \
    -DUMBRA_FUZZ_ENGINE="${LIB_FUZZING_ENGINE}"
  cmake --build "${build}" --parallel "$(nproc)" --target "${TARGETS[@]}"

  local target
  for target in "${TARGETS[@]}"; do
    cp "${build}/tests/fuzz/${target}" "${OUT}/"
    zip -q -j "${OUT}/${target}_seed_corpus.zip" \
      "${UMBRA}/tests/fuzz/corpus/${target}/"*
  done
}

main "$@"
