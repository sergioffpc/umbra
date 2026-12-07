# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# GoogleTest tests, one directory per module, mirroring src/. The umbra
# program of apps/umbra/ only glues the modules together and has no tests
# of its own: end_to_end/ runs the executable as a user does.

add_subdirectory(cluster)
add_subdirectory(coordinator)
add_subdirectory(core)
add_subdirectory(delegate)
add_subdirectory(device)
add_subdirectory(discovery)
add_subdirectory(end_to_end)
add_subdirectory(ext)
add_subdirectory(movie)
add_subdirectory(remote)
add_subdirectory(render)
add_subdirectory(resume)
