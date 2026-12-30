# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The render node's heartbeats while its films cross the connection, and what
# a partial film costs the coordinator node. Both run over a link that the
# benchmark plays on the loopback (link_emulator.h).

umbra_add_benchmark(
  umbra_network_service_benchmarks
  SOURCES
  film_benchmark.cc
  link_emulator.cc
  played_link.cc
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
  contract::stage_identity
  coordinator::run
  network::protocol
  network::service
  network::transport)
