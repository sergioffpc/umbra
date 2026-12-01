# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_benchmark(umbra_remote_benchmarks
                    SOURCES films_benchmark.cc workers_benchmark.cc
                    DEPENDS remote device cluster)
