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
  network::transport
  shared::film
  shared::metric
  shared::pass
  shared::product
  shared::stage_identity)
