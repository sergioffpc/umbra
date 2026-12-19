# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# Header-only and single-source: the CIE observer's numbers and the
# conversions between color spaces, which the devices' kernels compile.
umbra_add_module(
  base/colorimetry
  DEPENDS
  base::core)
