# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The OpenImageIO bridge's tests: the channels of a layer read back, and a layer
# added to an OpenEXR file that exists.

umbra_add_test(
  umbra_base_bridge_oiio_tests
  SOURCES
  add_layer_test.cc
  oiio_test.cc
  DEPENDS
  base::bridge::oiio
  base::core
  base::quantity)
