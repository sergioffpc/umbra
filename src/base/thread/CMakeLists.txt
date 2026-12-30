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

# The file that includes oneTBB keeps the default visibility in Release (see
# umbra_keep_default_visibility in cmake/UmbraModules.cmake).
umbra_keep_default_visibility(umbra_base_thread thread_setup.cc)
