# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The loader of the GPU module, linked into umbra, and (with UMBRA_GPU) the
# GPU module itself, libumbra-gpu.so, in backend/.

umbra_add_module(
  device/gpu
  SOURCES
  module.cc
  zone_steps.cc
  DEPENDS
  base::core
  base::diagnostic
  base::identity
  base::machine
  base::quantity
  contract::film
  contract::metric
  contract::pass
  contract::prim
  contract::product
  device::pipeline
  render::backend::guiding
  render::backend::integrator
  LINK
  ${CMAKE_DL_LIBS})
# Reported with the GPU module, apart from the rest (UmbraCoverage.cmake).
umbra_add_coverage_object(umbra_device_gpu GPU)

# The targets that read the module's ABI version, which a hash of the
# headers module_abi.h includes gives (UmbraModuleAbi.cmake): the loader,
# and with UMBRA_GPU the module itself.
set(abi_targets umbra_device_gpu)
if(UMBRA_GPU_ENABLED)
  add_subdirectory(backend)
  list(APPEND abi_targets umbra_device_gpu_backend)
endif()
umbra_add_module_abi_version(TEMPLATE module_abi_version.h.in
                             ROOT umbra/device/gpu/module_abi.h
                             TARGETS ${abi_targets})
