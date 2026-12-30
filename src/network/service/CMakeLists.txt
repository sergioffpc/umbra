# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  network/service
  SOURCES
  film_waits.cc
  frame_feeds.cc
  frame_service.cc
  node_guidance.cc
  outbox.cc
  render_node.cc
  DEPENDS
  base::core
  base::diagnostic
  base::identity
  base::machine
  base::quantity
  base::thread
  contract::film
  contract::metric
  contract::pass
  contract::product
  contract::stage_identity
  network::protocol
  network::transport)
