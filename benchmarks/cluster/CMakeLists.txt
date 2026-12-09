# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_benchmark(umbra_cluster_benchmarks
                    SOURCES connection_benchmark.cc
                    DEPENDS cluster)
# The connection in memory, the test double of tests/cluster/.
target_link_libraries(umbra_cluster_benchmarks
                      PRIVATE umbra_cluster_test_support)
