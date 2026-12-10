# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  remote
  SOURCES
  blocks.cc
  figures_wire.cc
  frame_feeds.cc
  frame_service.cc
  outbox.cc
  protocol.cc
  render_node.cc
  DEPENDS
  core
  cluster
  device
  render)
