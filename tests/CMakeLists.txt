# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# GoogleTest tests, one directory per module, mirroring src/. The umbra
# program of apps/umbra/ mostly glues the modules together: end_to_end/ runs
# the executable as a user does, umbra/ tests the one part it owns beyond
# the glue, how it presents the diagnostics base reports, and cpu_check/
# tests the one part of it that a user cannot reach, the CPU check, on the
# features of CPUs other than the host's. references/ renders small scenes
# with the executable and compares each with a reference image the
# repository keeps.

add_subdirectory(base/bridge)
add_subdirectory(base/colorimetry)
add_subdirectory(base/core)
add_subdirectory(base/diagnostic)
add_subdirectory(base/machine)
add_subdirectory(base/math)
add_subdirectory(base/quantity)
add_subdirectory(base/identity)
add_subdirectory(contract/film)
add_subdirectory(contract/metric)
add_subdirectory(contract/pass)
add_subdirectory(contract/prim)
add_subdirectory(contract/product)
add_subdirectory(contract/stage_digest)
add_subdirectory(contract/stage_identity)
add_subdirectory(coordinator/checkpoint)
add_subdirectory(coordinator/directory)
add_subdirectory(coordinator/image)
add_subdirectory(coordinator/run)
add_subdirectory(cpu_check)
add_subdirectory(denoise)
add_subdirectory(device/cpu)
add_subdirectory(device/gpu)
add_subdirectory(device/memory)
add_subdirectory(device/pipeline)
add_subdirectory(device/validation)
add_subdirectory(end_to_end)
add_subdirectory(movie)
add_subdirectory(network/discovery)
add_subdirectory(network/protocol)
add_subdirectory(network/service)
add_subdirectory(network/transport)
add_subdirectory(references)
add_subdirectory(render/backend/camera)
add_subdirectory(render/backend/density)
add_subdirectory(render/backend/guiding)
add_subdirectory(render/backend/integrator)
add_subdirectory(render/backend/light)
add_subdirectory(render/backend/material)
add_subdirectory(render/backend/pixel)
add_subdirectory(render/backend/spectrum)
add_subdirectory(render/frontend/delegate)
add_subdirectory(render/frontend/ies)
add_subdirectory(render/frontend/session)
add_subdirectory(render/frontend/subdivision)
add_subdirectory(umbra)
