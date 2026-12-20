# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# Header-only: the pixel filter and the accumulation of a device film.
umbra_add_module(
  render/backend/pixel
  DEPENDS
  base::colorimetry
  base::core
  base::math
  base::quantity
  contract::film
  contract::product)
