# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  network/protocol
  SOURCES
  figures_wire.cc
  film_sender.cc
  learning_messages.cc
  named_figures.cc
  protocol.cc
  DEPENDS
  base::core
  base::identity
  base::machine
  base::math
  base::quantity
  contract::film
  contract::metric
  contract::pass
  contract::product
  contract::stage_identity
  network::transport)
