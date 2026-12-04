# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  cluster
  SOURCES
  authentication.cc
  build.cc
  connection.cc
  frame.cc
  handshake.cc
  in_memory_transport.cc
  message.cc
  tcp_connection.cc
  tcp_transport.cc
  token.cc
  transport.cc
  DEPENDS
  core
  ext::sodium)
