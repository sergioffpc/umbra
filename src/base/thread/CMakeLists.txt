# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  base/thread
  SOURCES
  floating_point.cc
  signal_stack.cc
  thread_setup.cc
  DEPENDS
  base::core
  base::quantity)
