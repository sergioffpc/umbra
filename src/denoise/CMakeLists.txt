# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  denoise
  SOURCES
  denoise.cc
  denoise_plan.cc
  denoise_stats.cc
  DEPENDS
  base::bridge::json
  base::bridge::oiio
  base::core
  base::diagnostic
  base::math
  base::quantity
  base::thread
  contract::metric
  contract::product
  coordinator::directory
  coordinator::image)
