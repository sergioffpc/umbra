# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# Header-only and single-source: densities typed by their measure, and the
# warps that draw directions and points.
umbra_add_module(
  render/backend/density
  DEPENDS
  base::core
  base::math)
