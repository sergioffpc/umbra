# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Benchmarks of the umbra program's own parts, in apps/umbra/: a case
# compiles the sources it times into this executable, and sees their headers
# as they see one another, as tests/umbra/ does.

set(app_dir "${PROJECT_SOURCE_DIR}/apps/umbra")
umbra_add_benchmark(umbra_app_benchmarks
                    SOURCES checkpoint_benchmark.cc "${app_dir}/checkpoint.cc"
                            "${app_dir}/resume.cc"
                    DEPENDS core device ext::oiio)
target_include_directories(umbra_app_benchmarks PRIVATE "${app_dir}")
# The delegate's headers declare the checkpoint's types; nothing of it is
# linked, so that no OpenUSD library loads into the benchmark.
target_link_libraries(umbra_app_benchmarks PRIVATE
                      "$<COMPILE_ONLY:umbra::delegate>")
target_compile_definitions(
  umbra_app_benchmarks
  PRIVATE UMBRA_BENCH_SCENES_DIR="${PROJECT_SOURCE_DIR}/build/bench/scenes")
