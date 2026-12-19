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
#   - hidden visibility tells LTO that a class is whole inside umbra, so
#     whole-program vtables devirtualize its virtual calls, and gives its
#     type_info a copy of umbra's own. Both are wrong for the classes of a
#     third-party library, whose shared objects hold subclasses umbra never
#     sees and the type_info that libc++ compares by address. The bridges and
#     those modules of the render frontend, the only code that includes
#     third-party headers, keep the default visibility
#     (umbra_enable_exceptions), as Debug does; the rest of umbra keeps both
#     for its own classes;
#   - Release keeps the frame pointers, including in leaf functions, so that
#     profilers (perf) unwind call stacks cheaply and reliably; the cost is
#     about 1%, and the major Linux distributions build this way too;
#   - source paths in __FILE__ and std::source_location are relative to the
#     repository ("src/device/gpu/module.cc"), as trace lines show them;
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
# by the helpers in UmbraModules.cmake.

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
find_program(UMBRA_CCACHE ccache)
if(UMBRA_CCACHE)
  foreach(language IN ITEMS CXX CUDA)
    if(NOT DEFINED CMAKE_${language}_COMPILER_LAUNCHER)
      set(CMAKE_${language}_COMPILER_LAUNCHER
          "${UMBRA_CCACHE}"
          "extra_files_to_hash=${PROJECT_SOURCE_DIR}/sanitizers/ubsan_ignorelist.txt")
    endif()
  endforeach()
  # The devcontainer sets ccache's base_dir to /workspaces. ccache then
  # gives the compiler paths relative to the build tree, such as
  # ../../src/base/diagnostic/log.cc, and worktrees share objects. The maps
  # write those paths from the source root, src/base/diagnostic/log.cc, in
  # the debug info and in __FILE__, as -fmacro-prefix-map does for absolute
  # paths. The debug info names the compile's directory as ".", the same in
  # every tree. Without base_dir, only that last map applies.
  file(RELATIVE_PATH umbra_root_from_build "${CMAKE_BINARY_DIR}"
       "${PROJECT_SOURCE_DIR}")
  # One trailing slash, which RELATIVE_PATH may or may not give.
  string(REGEX REPLACE "/*$" "" umbra_root_from_build
         "${umbra_root_from_build}")
  add_compile_options(
    "$<$<COMPILE_LANGUAGE:CXX>:-fdebug-prefix-map=${CMAKE_BINARY_DIR}=.>"
    "$<$<COMPILE_LANGUAGE:CXX>:-fdebug-prefix-map=${umbra_root_from_build}/=>"
    "$<$<COMPILE_LANGUAGE:CXX>:-fmacro-prefix-map=${umbra_root_from_build}/=>")
endif()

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
    -fmacro-prefix-map=${PROJECT_SOURCE_DIR}/=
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
