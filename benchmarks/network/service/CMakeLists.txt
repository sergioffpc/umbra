# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The render node's heartbeats while its films cross the connection, over a
# link that the benchmark plays on the loopback (link_emulator.h).

umbra_add_benchmark(
  umbra_network_service_benchmarks
  SOURCES
  link_emulator.cc
  render_node_benchmark.cc
  DEPENDS
  base::core
  base::identity
  base::machine
  base::quantity
  contract::film
  contract::metric
  contract::pass
  contract::product
  contract::provenance
  network::protocol
  network::service
  network::transport)
