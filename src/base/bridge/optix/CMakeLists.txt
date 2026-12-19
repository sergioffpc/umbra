# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The OptiX bridge, linked only into the GPU module (src/device/gpu/backend):
# optixInit loads the driver's OptiX runtime, through which every host call
# goes. It sees the CUDA headers for the driver's types that OptiX takes, and
# math's for the ray parameter its programs take.

umbra_add_bridge(
  optix
  LOADABLE
  SOURCES
  errors.cc
  host.cc
  optix.cc
  owners.cc
  HEADERS
  base/core
  base/diagnostic
  base/math
  base/quantity
  LINK
  CUDA::toolkit
  umbra::optix)
