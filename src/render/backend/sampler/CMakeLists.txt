# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(OpenQMC CONFIG REQUIRED)

# Header-only and single-source: the sample points of a path, from OpenQMC.
umbra_add_module(
  render/backend/sampler
  DEPENDS
  base::core
  base::math
  base::quantity
  LINK
  OpenQMC::OpenQMC)
