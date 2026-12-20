# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(embree 4 CONFIG REQUIRED)

# The tsan preset needs the libembree4 instrumented with ThreadSanitizer
# (cmake/UmbraSanitizers.cmake): with the plain one, TSan cannot see the
# waits of Embree's builds and reports races on their stacks.
if(UMBRA_SANITIZER STREQUAL "thread")
  set(umbra_embree_instrumented FALSE)
  foreach(prefix IN LISTS umbra_tsan_prefixes)
    cmake_path(IS_PREFIX prefix "${embree_DIR}" NORMALIZE is_under)
    if(is_under)
      set(umbra_embree_instrumented TRUE)
    endif()
  endforeach()
  if(NOT umbra_embree_instrumented)
    message(FATAL_ERROR
            "UMBRA_SANITIZER=thread needs the ThreadSanitizer Embree in "
            "<prefix>/tsan (found ${embree_DIR}); rebuild the deps layer, "
            "which installs it there")
  endif()
endif()

umbra_add_bridge(
  embree
  SOURCES
  conversions.cc
  embree.cc
  DEPENDS
  base::core
  base::diagnostic
  base::math
  base::quantity
  LINK
  embree)
