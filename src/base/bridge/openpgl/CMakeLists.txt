# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(openpgl 0.7.1 CONFIG REQUIRED)

# The tsan preset needs the libopenpgl instrumented with ThreadSanitizer
# (cmake/UmbraSanitizers.cmake): with the plain one, TSan cannot see the
# waits of a field's training and reports races on the caller's stack.
if(UMBRA_SANITIZER STREQUAL "thread")
  set(umbra_openpgl_instrumented FALSE)
  foreach(prefix IN LISTS umbra_tsan_prefixes)
    cmake_path(IS_PREFIX prefix "${openpgl_DIR}" NORMALIZE is_under)
    if(is_under)
      set(umbra_openpgl_instrumented TRUE)
    endif()
  endforeach()
  if(NOT umbra_openpgl_instrumented)
    message(FATAL_ERROR
            "UMBRA_SANITIZER=thread needs the ThreadSanitizer Open PGL in "
            "<prefix>/tsan (found ${openpgl_DIR}); rebuild the deps layer, "
            "which installs it there")
  endif()
endif()

umbra_add_bridge(
  openpgl
  SOURCES
  distribution.cc
  field.cc
  openpgl.cc
  DEPENDS
  base::core
  base::diagnostic
  base::math
  base::quantity
  LINK
  openpgl::openpgl)
