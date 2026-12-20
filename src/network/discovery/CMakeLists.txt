# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  network/discovery
  SOURCES
  announcer.cc
  browser.cc
  cluster.cc
  exchange.cc
  finder.cc
  names.cc
  responder.cc
  DEPENDS
  base::bridge::mdns
  base::core
  base::diagnostic
  base::identity
  base::quantity
  base::thread
  network::transport)
