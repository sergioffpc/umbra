# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Precompiled headers. Most of a compile's time goes to reading headers, and
# about half of that goes to the headers of the C++ standard library, which
# nearly every source includes. A precompiled header holds such headers
# already parsed: the build parses them once, and every compile loads the
# result instead of parsing them again.
#
# umbra's precompiled header holds the standard library's most included
# headers and, on amd64, the compiler's vector intrinsics, which Imath's
# half.h includes. These headers change only with the toolchain, and every
# module may include them. umbra's own headers and those of its dependencies
# stay out: a change to one of them recompiles only the sources that include
# it, and a module sees only the headers of the modules it depends on.
#
# A source still includes each header it uses. The precompiled header hides a
# missing #include of the standard library from the compiler, and clang-tidy's
# misc-include-cleaner reports it.
#
# A compile loads a precompiled header only when it has the same language
# options as the compile that built it. So two targets build one each, and
# every other target reuses one of the two:
#
#   umbra_pch             for the targets built without exceptions and RTTI,
#                         the default (UmbraCompiler.cmake);
#   umbra_pch_exceptions  for the targets built with both, the bridges and
#                         the modules added with EXCEPTIONS.
#
# A target reuses one only when its compile options are those of the
# precompiled header. So three kinds of compile load none: those of a
# position-independent target (a loadable module or a LOADABLE bridge), those
# of a target with options of its own (the device code, or the -O2 of a
# generator of the build), and those of a source with options of its own,
# such as cpu_check.cc and its -march.
#
# The target umbra_precompiled_headers builds both. The C++ linters build it
# before they read the compilation database, whose commands load the
# precompiled headers (checks/lint.py). With UMBRA_PRECOMPILE_HEADERS off, it
# builds nothing and every compile parses every header it includes.
#
# Under ccache, the precompiled header is an input of every compile that
# loads it. -fno-pch-timestamp leaves the build's time out of it, so that a
# precompiled header built again is the same file, and the sloppiness that
# UmbraCompiler.cmake gives ccache lets it cache the compiles that use one.
#
# A precompiled header records the absolute paths of the files it is built
# from, and clang refuses to load one whose files are gone. ccache rewrites
# the paths under its base directory as relative ones, so the command that
# builds a precompiled header is the same in every checkout, and ccache may
# hand one build tree the precompiled header of another, which may be deleted
# since. -fmodules-embed-all-files puts the content of those files in the
# precompiled header, and clang reads them from there: it loads wherever it
# was built. So every checkout shares the cached precompiled header, and the
# compiles that load it.
#
# The settings apply at the end of the configure, to every target that
# umbra_apply_settings (UmbraModules.cmake) recorded.

include_guard(GLOBAL)

option(UMBRA_PRECOMPILE_HEADERS
       "Precompile the standard library's headers" ON)

# The headers that at least a few dozen of umbra's sources include, and those
# that Imath's headers include in nearly every source (<iostream>,
# <immintrin.h>).
set(UMBRA_PRECOMPILED_HEADERS
    <algorithm> <array> <atomic> <bit> <chrono> <cmath> <cstddef> <cstdint>
    <expected> <filesystem> <format> <fstream> <functional> <iostream>
    <iterator> <limits> <map> <memory> <mutex> <numbers> <optional> <ranges>
    <span> <string> <string_view> <system_error> <thread> <tuple>
    <type_traits> <utility> <variant> <vector>)
if(CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
  list(APPEND UMBRA_PRECOMPILED_HEADERS <immintrin.h>)
endif()

# Records a target for the precompiled headers.
function(umbra_record_precompiled_headers target)
  set_property(GLOBAL APPEND PROPERTY UMBRA_PRECOMPILED_HEADER_TARGETS
               ${target})
endfunction()

# Defines the target that builds a precompiled header, from a source that
# includes nothing else, with the settings of every umbra target, and with
# exceptions and RTTI when EXCEPTIONS is given. Sets <options_out> to its
# compile options, which a target that reuses the precompiled header has.
function(umbra_define_precompiled_header target options_out)
  cmake_parse_arguments(PARSE_ARGV 2 arg "EXCEPTIONS" "" "")
  set(source "${PROJECT_BINARY_DIR}/precompiled_headers/${target}.cc")
  file(CONFIGURE OUTPUT "${source}"
       CONTENT "// Builds the precompiled header of ${target}.\n")
  add_library(${target} OBJECT "${source}")
  umbra_apply_compiler_settings(${target})
  umbra_apply_warnings(${target})
  umbra_apply_safety(${target})
  umbra_apply_sanitizers(${target})
  umbra_apply_hardening(${target})
  umbra_apply_coverage(${target})
  if(arg_EXCEPTIONS)
    umbra_enable_exceptions(${target})
  endif()
  get_target_property(options ${target} COMPILE_OPTIONS)
  set(${options_out} "${options}" PARENT_SCOPE)
  target_compile_options(
    ${target} PRIVATE "SHELL:-Xclang -fno-pch-timestamp"
    "SHELL:-Xclang -fmodules-embed-all-files")
  target_precompile_headers(${target} PRIVATE ${UMBRA_PRECOMPILED_HEADERS})
endfunction()

# Leaves out the precompiled header from the sources of a target with
# compile options of their own. A source named by a relative path is
# relative to the directory of its target.
function(umbra_skip_precompiled_header_of_own_options target)
  get_target_property(sources ${target} SOURCES)
  get_target_property(directory ${target} SOURCE_DIR)
  foreach(source IN LISTS sources)
    cmake_path(ABSOLUTE_PATH source BASE_DIRECTORY "${directory}"
               OUTPUT_VARIABLE path)
    get_source_file_property(options "${path}" TARGET_DIRECTORY ${target}
                             COMPILE_OPTIONS)
    if(options)
      set_source_files_properties("${path}" TARGET_DIRECTORY ${target}
                                  PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    endif()
  endforeach()
endfunction()

# Gives every recorded target whose compile options are those of a
# precompiled header that precompiled header. A target with options of its
# own, such as an -O2 or -fPIC, gets none.
function(umbra_apply_precompiled_headers)
  add_custom_target(umbra_precompiled_headers)
  if(NOT UMBRA_PRECOMPILE_HEADERS)
    return()
  endif()
  umbra_define_precompiled_header(umbra_pch default_options)
  umbra_define_precompiled_header(umbra_pch_exceptions exceptions_options
                                  EXCEPTIONS)
  add_dependencies(umbra_precompiled_headers umbra_pch umbra_pch_exceptions)
  get_property(targets GLOBAL PROPERTY UMBRA_PRECOMPILED_HEADER_TARGETS)
  foreach(target IN LISTS targets)
    get_target_property(options ${target} COMPILE_OPTIONS)
    get_target_property(type ${target} TYPE)
    get_target_property(pic ${target} POSITION_INDEPENDENT_CODE)
    if(type STREQUAL "MODULE_LIBRARY" OR type STREQUAL "SHARED_LIBRARY"
       OR pic)
      continue()
    elseif(options STREQUAL default_options)
      target_precompile_headers(${target} REUSE_FROM umbra_pch)
    elseif(options STREQUAL exceptions_options)
      target_precompile_headers(${target} REUSE_FROM umbra_pch_exceptions)
    else()
      continue()
    endif()
    umbra_skip_precompiled_header_of_own_options(${target})
  endforeach()
endfunction()

cmake_language(DEFER DIRECTORY "${PROJECT_SOURCE_DIR}"
               CALL umbra_apply_precompiled_headers)
