# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_benchmark(umbra_cluster_benchmarks
                    SOURCES connection_benchmark.cc
                    DEPENDS cluster)
