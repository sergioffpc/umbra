# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  denoise
  SOURCES
  denoise.cc
  denoise_plan.cc
  denoise_stats.cc
  denoiser.cc
  DEPENDS
  base::bridge::json
  base::bridge::oidn
  base::bridge::oiio
  base::core
  base::diagnostic
  base::identity
  base::machine
  base::math
  base::quantity
  base::thread
  contract::metric
  contract::product
  coordinator::directory)
