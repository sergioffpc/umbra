# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Benchmarks of the umbra program's own parts, in apps/umbra/: a case
# compiles the sources it times into this executable, and sees their headers
# as they see one another, as tests/umbra/ does.

set(app_dir "${PROJECT_SOURCE_DIR}/apps/umbra")
# The tev display implements the delegate's Display, whose destructor the
# delegate defines, so the delegate is linked; the checkpoint's cases use
# only its headers.
umbra_add_benchmark(umbra_app_benchmarks
                    SOURCES checkpoint_benchmark.cc "${app_dir}/checkpoint.cc"
                            "${app_dir}/resume.cc"
                            tev_benchmark.cc "${app_dir}/tev.cc"
                            "${app_dir}/channels.cc"
                            "${app_dir}/command_line.cc"
                    DEPENDS core delegate device ext::oiio)
target_include_directories(umbra_app_benchmarks PRIVATE "${app_dir}")
target_compile_definitions(
  umbra_app_benchmarks
  PRIVATE UMBRA_BENCH_SCENES_DIR="${PROJECT_SOURCE_DIR}/build/bench/scenes")
