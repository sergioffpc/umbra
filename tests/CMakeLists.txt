# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# GoogleTest tests, one directory per module, mirroring src/. The umbra
# program of apps/umbra/ mostly glues the modules together: end_to_end/ runs
# the executable as a user does, umbra/ tests the one part it owns beyond
# the glue, how it presents the diagnostics core reports, and cpu_check/
# tests the one part of it that a user cannot reach, the CPU check, on the
# features of CPUs other than the host's. references/ renders small scenes
# with the executable and compares each with a reference image the
# repository keeps.

add_subdirectory(camera)
add_subdirectory(cluster)
add_subdirectory(coordinator)
add_subdirectory(core)
add_subdirectory(cpu_check)
add_subdirectory(delegate)
add_subdirectory(device)
add_subdirectory(discovery)
add_subdirectory(end_to_end)
add_subdirectory(ext)
add_subdirectory(film)
add_subdirectory(integrator)
add_subdirectory(light)
add_subdirectory(material)
add_subdirectory(math)
add_subdirectory(movie)
add_subdirectory(references)
add_subdirectory(remote)
add_subdirectory(render)
add_subdirectory(resume)
add_subdirectory(sampling)
add_subdirectory(spectrum)
add_subdirectory(umbra)
