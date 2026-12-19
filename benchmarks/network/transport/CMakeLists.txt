# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_benchmark(umbra_network_transport_benchmarks
                    SOURCES connection_benchmark.cc
                    DEPENDS base::core base::identity base::quantity
                            network::transport)
# The connection in memory, the test double of tests/network/transport/.
target_link_libraries(umbra_network_transport_benchmarks
                      PRIVATE umbra_network_transport_test_support)
