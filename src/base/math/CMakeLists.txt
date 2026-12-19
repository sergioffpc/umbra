# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# Imath, the math framework underneath umbra's own math types
# (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
find_package(Imath 3.2 CONFIG REQUIRED)

# Header-only and single-source: its includers compile it, the devices'
# kernels among them.
umbra_add_module(
  base/math
  DEPENDS
  base::core
  base::quantity
  LINK
  Imath::Imath)
