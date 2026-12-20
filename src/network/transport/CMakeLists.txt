# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  network/transport
  SOURCES
  authentication.cc
  connection.cc
  frame.cc
  handshake.cc
  message.cc
  tcp_connection.cc
  tcp_transport.cc
  token.cc
  transport.cc
  DEPENDS
  base::bridge::sodium
  base::core
  base::diagnostic
  base::identity
  base::quantity)
