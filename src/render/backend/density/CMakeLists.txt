# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# Header-only and single-source: densities typed by their measure, their MIS
# weight, and the choice among discrete alternatives.
umbra_add_module(
  render/backend/density
  DEPENDS
  base::core
  base::math
  base::quantity)
