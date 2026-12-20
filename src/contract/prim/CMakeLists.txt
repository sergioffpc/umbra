# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# Header-only: the render data a change set carries to a device.
umbra_add_module(
  contract/prim
  DEPENDS
  base::colorimetry
  base::core
  base::math
  base::quantity)
