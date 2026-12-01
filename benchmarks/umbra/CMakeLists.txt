# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Benchmarks of the umbra program's own parts, in apps/umbra/: a case
# compiles the sources it times into this executable, and sees their headers
# as they see one another.

umbra_add_benchmark(umbra_app_benchmarks DEPENDS core)
target_include_directories(umbra_app_benchmarks
                           PRIVATE "${PROJECT_SOURCE_DIR}/apps/umbra")
