# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  remote
  SOURCES
  blocks.cc
  change_set_wire.cc
  films.cc
  messages.cc
  outbox.cc
  protocol.cc
  render_node.cc
  returned_passes.cc
  stage_copy.cc
  worker.cc
  workers.cc
  DEPENDS
  core
  cluster
  device
  render)
