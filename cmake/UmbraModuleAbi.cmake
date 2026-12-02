# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
#   umbra_add_module_abi_version(TEMPLATE <file.in> ROOT <header>
#                                TARGETS <target>...)
#
# Generates, as the project is configured and again on every build, the
# header of the GPU module's ABI version,
# umbra/device/gpu/module_abi_version.h, from TEMPLATE, and lets each of
# TARGETS see it: PUBLIC for a static module, so that whatever links it sees
# it too, PRIVATE for a loadable module. The template sees one variable
# (@VAR@ syntax):
#
#   UMBRA_MODULE_ABI_VERSION  a 32-bit hash, 0x and eight hex digits, of the
#                             headers that define the ABI: ROOT, a path
#                             under include/, and every header of include/
#                             it includes, directly or not
#
# The ABI is whatever those headers declare, so the version changes whenever
# one of them does, in a development tree too, and nothing is raised by
# hand. ROOT is the one place that names them: a header ROOT comes to
# include joins the hash with no other edit. The header is rewritten only
# when the hash changes, so only what includes it recompiles. Generated as
# the project is configured, it is there for a tool that reads the sources
# of a tree configured and not built, such as clang-tidy.

include_guard(GLOBAL)

set(UMBRA_MODULE_ABI_SCRIPT
    "${CMAKE_CURRENT_LIST_DIR}/GenerateModuleAbiVersion.cmake")

function(umbra_add_module_abi_version)
  cmake_parse_arguments(PARSE_ARGV 0 arg "" "TEMPLATE;ROOT" "TARGETS")
  cmake_path(ABSOLUTE_PATH arg_TEMPLATE
             BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  set(include_root "${PROJECT_BINARY_DIR}/module-abi")
  set(output "${include_root}/umbra/device/gpu/module_abi_version.h")

  set(generate
      "${CMAKE_COMMAND}"
      "-DINCLUDE_DIR=${PROJECT_SOURCE_DIR}/include"
      "-DROOT=${arg_ROOT}"
      "-DTEMPLATE=${arg_TEMPLATE}"
      "-DOUTPUT=${output}"
      -P "${UMBRA_MODULE_ABI_SCRIPT}")
  execute_process(COMMAND ${generate} COMMAND_ERROR_IS_FATAL ANY)
  add_custom_target(umbra_module_abi_version
    COMMAND ${generate}
    BYPRODUCTS "${output}"
    COMMENT "Hashing the GPU module's ABI"
    VERBATIM)
  foreach(target IN LISTS arg_TARGETS)
    get_target_property(type ${target} TYPE)
    if(type STREQUAL "MODULE_LIBRARY")
      target_include_directories(${target} PRIVATE "${include_root}")
    else()
      target_include_directories(${target} PUBLIC "${include_root}")
    endif()
    add_dependencies(${target} umbra_module_abi_version)
  endforeach()
endfunction()
