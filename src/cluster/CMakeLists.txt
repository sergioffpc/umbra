# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  cluster
  SOURCES
  build.cc
  connection.cc
  frame.cc
  handshake.cc
  in_memory_transport.cc
  message.cc
  tcp_connection.cc
  tcp_transport.cc
  transport.cc
  DEPENDS
  core)
