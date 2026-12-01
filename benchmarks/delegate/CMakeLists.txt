# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Benchmarks of the render delegate: a session opened on the scenes that
# forge/bench_scenes.py generates in build/bench/scenes/.

umbra_add_benchmark(umbra_delegate_benchmarks
                    SOURCES session_benchmark.cc
                    DEPENDS delegate device device::cpu ext::embree ext::ocio
                            ext::oidn ext::oiio ext::opensubdiv ext::openvdb
                            ext::osl ext::usd)
target_compile_definitions(
  umbra_delegate_benchmarks
  PRIVATE UMBRA_BENCH_SCENES_DIR="${PROJECT_SOURCE_DIR}/build/bench/scenes")
