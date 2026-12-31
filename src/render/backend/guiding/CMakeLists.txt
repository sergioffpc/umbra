# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# The reader of a guiding field: single-source code that finds a point's
# region, gives the density of a direction and draws one. Host code checks the
# bytes of a field once, before any device reads them.
umbra_add_module(
  render/backend/guiding
  SOURCES
  field_arrays.cc
  DEPENDS
  base::core
  base::math
  base::quantity
  render::backend::density)
