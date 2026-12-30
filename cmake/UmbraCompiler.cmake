# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Compiler, language and code generation settings shared by every umbra
# target:
#
#   - C++23 without compiler extensions, built with clang against libc++,
#     compiler-rt and libunwind, linked with lld: no GCC runtime library;
#   - the LLVM binary tools (llvm-ar, llvm-ranlib, llvm-nm), required to
#     archive the LTO bitcode of the static modules;
#   - no exceptions and no RTTI (the bridges and the modules of the render
#     frontend that include OpenUSD re-enable both, through
#     umbra_enable_exceptions);
#   - every build type targets UMBRA_ARCH, the one baseline of the target
#     the build runs on, and uses the same floating-point flags, so Debug
#     and Release compute identical results;
#   - Release adds -O3 (CMake's default), full LTO, whole-program vtables,
#     hidden visibility, no semantic interposition and no PLT;
#   - hidden visibility tells LTO that a class is whole inside umbra: umbra
#     sees every subclass of it. Whole-program vtables then turn a virtual
#     call into a direct call when umbra holds one override of the function,
#     and hidden visibility gives a class's type_info a copy of umbra's own.
#     Both are wrong for a third-party class whose shared object makes
#     objects of subclasses umbra never sees, and holds the type_info that
#     libc++ compares by address;
#   - oneTBB is such a library. tbb::task_group counts its running tasks in
#     a d1::wait_tree_vertex_interface, a class with virtual reserve and
#     release. The group's own counter is a wait_context_vertex, the one
#     subclass in oneTBB's headers, but each task is counted through the
#     thread_reference_vertex that libtbb returns from
#     r1::get_thread_reference_vertex, a subclass inside libtbb. Under the
#     Release flags, LTO calls wait_context_vertex::reserve on it: the
#     group's counter is never raised, and task_group::wait returns before
#     its tasks run. tbb::parallel_for counts its tasks without a virtual
#     call, and a task_scheduler_observer's virtual functions are called by
#     libtbb alone, so neither breaks. OpenSubdiv's classes are not affected
#     either: OpenSubdiv's own code makes every call through their vtables;
#   - so the code that includes third-party C++ headers keeps the default
#     visibility in Release, as Debug does: the bridges and the modules built
#     with exceptions as whole targets (umbra_enable_exceptions), and in
#     every other target the files whose includes reach oneTBB, directly or
#     through umbra's headers or OpenUSD's, one by one
#     (umbra_keep_default_visibility). `forge lint --only visibility` checks
#     that those files, and no others, are marked. The rest of umbra keeps
#     hidden visibility and whole-program vtables for its own classes;
#   - Release keeps the frame pointers, including in leaf functions, so that
#     profilers (perf) unwind call stacks cheaply and reliably; the cost is
#     about 1%, and the major Linux distributions build this way too;
#   - source paths in __FILE__, std::source_location and the debug info are
#     relative to the repository ("src/device/gpu/module.cc"), as trace
#     lines show them, and those of files under the build tree relative to
#     it: every build tree records the same paths;
#   - UMBRA_TIME_TRACE writes a -ftime-trace JSON file per translation unit
#     next to its object file;
#   - ccache, when the build finds it, launches the C++ and CUDA compilers,
#     unless the configure names another launcher. A file compiled before
#     with the same source, flags and compiler is then taken from its cache
#     instead of compiled again; the repository-relative source paths above
#     keep those hits across build trees. The image carries it; a build
#     without it compiles every file as usual.
#
# The settings apply through umbra_apply_compiler_settings(<target>), called
# by the helpers in UmbraModules.cmake. The launcher and the path maps apply
# to every C++ target.

include_guard(GLOBAL)

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  message(FATAL_ERROR
          "umbra builds with clang only (found ${CMAKE_CXX_COMPILER_ID}); "
          "build inside the devcontainer")
endif()

# The two targets of docs/adr/0029-linux-arm64-is-a-native-target.md, each
# built natively, with one baseline each, chosen by the processor the build
# runs on:
#
#   amd64  -march=x86-64-v3: the ISA level with AVX2, FMA and BMI2;
#   arm64  -march=armv8.2-a+fp16+dotprod+rcpc: Armv8.2-A, with LSE, and
#          the half-precision arithmetic, dot products and release-consistent
#          loads of the Neoverse N1, scheduled for no core in particular, as
#          -mtune=generic would
#          (docs/adr/0060-linux-arm64-is-built-for-armv8-2-a.md).
#
# UMBRA_ARCH, given to -march, may be set to another target.
# UMBRA_ARCH_BASELINE is the -march that every CPU of the target runs, the
# one the CPU check is compiled for (apps/umbra/cpu_check.cc).
if(CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
  set(UMBRA_ARCH_BASELINE x86-64)
  set(umbra_default_arch x86-64-v3)
elseif(CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
  set(UMBRA_ARCH_BASELINE armv8-a)
  set(umbra_default_arch armv8.2-a+fp16+dotprod+rcpc)
else()
  message(FATAL_ERROR
          "umbra targets x86_64 and aarch64 only (found "
          "${CMAKE_SYSTEM_PROCESSOR})")
endif()
set(UMBRA_ARCH "${umbra_default_arch}" CACHE STRING
    "Target architecture (-march) of every build type")
# A build tree configured before ADR 0060 cached the arm64 default of then,
# apple-m1, a CPU for -mcpu that -march does not take: it takes the default.
# Delete this once no build tree from before 0.3.0 is left.
if(UMBRA_ARCH STREQUAL "apple-m1")
  set_property(CACHE UMBRA_ARCH PROPERTY VALUE "${umbra_default_arch}")
endif()
option(UMBRA_TIME_TRACE "Write a -ftime-trace file per translation unit" OFF)

# ccache hashes the compiler's flags but not the files they name, and the
# sanitizer presets compile with -fsanitize-ignorelist: an entry added to
# sanitizers/ubsan_ignorelist.txt would leave the cached objects, compiled
# without it, in use. extra_files_to_hash puts the file's content in every
# object's key.
#
# ccache caches a compile that loads a precompiled header
# (UmbraPrecompiledHeaders.cmake) only with the sloppiness pch_defines and
# time_macros. Its key then holds the precompiled header's content, which
# holds every macro the header defines and no time of its build. A
# sloppiness on the command line replaces the one of the environment, so the
# launcher adds the environment's at configure time: CI's
# (.github/workflows/ci.yml) lets ccache look a compile up by its direct key
# after a checkout, the only key a compile that loads a precompiled header
# has.
set(umbra_ccache_sloppiness pch_defines time_macros)
if(DEFINED ENV{CCACHE_SLOPPINESS})
  string(REPLACE "," ";" umbra_environment_sloppiness
         "$ENV{CCACHE_SLOPPINESS}")
  list(APPEND umbra_ccache_sloppiness ${umbra_environment_sloppiness})
endif()
list(REMOVE_DUPLICATES umbra_ccache_sloppiness)
list(JOIN umbra_ccache_sloppiness "," umbra_ccache_sloppiness)
find_program(UMBRA_CCACHE ccache)
if(UMBRA_CCACHE)
  foreach(language IN ITEMS CXX CUDA)
    if(NOT DEFINED CMAKE_${language}_COMPILER_LAUNCHER)
      set(CMAKE_${language}_COMPILER_LAUNCHER
          "${UMBRA_CCACHE}"
          "extra_files_to_hash=${PROJECT_SOURCE_DIR}/sanitizers/ubsan_ignorelist.txt"
          "sloppiness=${umbra_ccache_sloppiness}")
    endif()
  endforeach()
endif()

# A binary records the paths of the files it is compiled from, in __FILE__,
# in std::source_location and in the debug info. The prefix maps make these
# paths the same in every build tree, with ccache or without:
#
#   - a source is named from the source root, src/base/diagnostic/log.cc;
#   - a file under the build tree is named from the build tree's root. A
#     module's headers are reached through a link there (UmbraModules.cmake):
#     log.h is module-include/umbra_base_diagnostic/umbra/base/diagnostic/
#     log.h;
#   - the debug info names the compile's directory as ".".
#
# Without ccache, or with ccache and no base_dir, as in CI, the compiler sees
# absolute paths. The maps of the source root and of the build tree shorten
# them. The devcontainer sets ccache's base_dir to /workspaces. ccache then
# gives the compiler paths relative to the build tree, and worktrees share
# objects. A source is then ../../src/base/diagnostic/log.cc, which the map
# of the source root seen from the build tree shortens. A header is already
# module-include/..., which no map changes.
#
# The presets' build trees lie in the source tree, so a path under one
# matches both maps. -fmacro-prefix-map applies the longest prefix that
# matches, and -fdebug-prefix-map the last one given. The maps of the build
# tree are the longer ones, and come last.
file(RELATIVE_PATH umbra_root_from_build "${CMAKE_BINARY_DIR}"
     "${PROJECT_SOURCE_DIR}")
# One trailing slash, which RELATIVE_PATH may or may not give.
string(REGEX REPLACE "/*$" "" umbra_root_from_build
       "${umbra_root_from_build}")
add_compile_options(
  "$<$<COMPILE_LANGUAGE:CXX>:-fmacro-prefix-map=${PROJECT_SOURCE_DIR}/=>"
  "$<$<COMPILE_LANGUAGE:CXX>:-fmacro-prefix-map=${CMAKE_BINARY_DIR}/=>"
  "$<$<COMPILE_LANGUAGE:CXX>:-fmacro-prefix-map=${umbra_root_from_build}/=>"
  "$<$<COMPILE_LANGUAGE:CXX>:-fdebug-prefix-map=${PROJECT_SOURCE_DIR}/=>"
  "$<$<COMPILE_LANGUAGE:CXX>:-fdebug-prefix-map=${CMAKE_BINARY_DIR}=.>"
  "$<$<COMPILE_LANGUAGE:CXX>:-fdebug-prefix-map=${CMAKE_BINARY_DIR}/=>"
  "$<$<COMPILE_LANGUAGE:CXX>:-fdebug-prefix-map=${umbra_root_from_build}/=>")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# umbra uses no C++20 modules; skip the dependency scan they need.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The LLVM binary tools that sit next to the compiler.
cmake_path(GET CMAKE_CXX_COMPILER PARENT_PATH umbra_compiler_dir)
file(REAL_PATH "${CMAKE_CXX_COMPILER}" umbra_compiler_real)
cmake_path(GET umbra_compiler_real PARENT_PATH umbra_compiler_real_dir)
foreach(umbra_tool IN ITEMS ar ranlib nm)
  string(TOUPPER "${umbra_tool}" umbra_tool_var)
  find_program(UMBRA_LLVM_${umbra_tool_var} NAMES llvm-${umbra_tool}
               HINTS "${umbra_compiler_dir}" "${umbra_compiler_real_dir}"
               REQUIRED)
  set(CMAKE_${umbra_tool_var} "${UMBRA_LLVM_${umbra_tool_var}}"
      CACHE FILEPATH "" FORCE)
endforeach()

function(umbra_apply_compiler_settings target)
  target_compile_options(${target} PRIVATE
    -stdlib=libc++
    -fno-exceptions
    -fno-rtti
    -march=${UMBRA_ARCH}
    -fno-math-errno
    -ffp-contract=on
    -fno-trapping-math
    $<$<BOOL:${UMBRA_TIME_TRACE}>:-ftime-trace>
    $<$<CONFIG:Release>:-flto=full -fwhole-program-vtables
      -fvisibility=hidden -fvisibility-inlines-hidden
      -fno-semantic-interposition -fno-plt
      -fno-omit-frame-pointer -mno-omit-leaf-frame-pointer>)
  # A build ID in every binary, which lld leaves out unless asked: the crash
  # report names each object's (apps/umbra/crash_report.h), so that
  # a report is symbolized with the debug info of the very build it came
  # from.
  target_link_options(${target} PRIVATE
    -stdlib=libc++
    -rtlib=compiler-rt
    -unwindlib=libunwind
    -fuse-ld=lld
    -Wl,--build-id
    $<$<CONFIG:Release>:-flto=full -fwhole-program-vtables>)
endfunction()
