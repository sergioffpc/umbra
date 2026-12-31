# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Helpers that define every umbra target with the project settings (compiler,
# warnings, safety, sanitizers, hardening and coverage). Every module and
# loadable module links oneTBB (TBB::tbb), the thread pool of the process, and
# may include its headers directly (docs/adr/0001-onetbb-thread-pool.md);
# executables get it through their modules.
#
#   umbra_add_module(<module> [EXCEPTIONS] [SOURCES <file>...]
#                    [DEPENDS <module>...] [LINK <target>...])
#
# Adds a static library from the sources in src/<module>/. A module is named
# by its path, its group first, as render/backend/sampler: its target is
# umbra_render_backend_sampler and its alias umbra::render::backend::sampler.
# A module without SOURCES is header-only, an interface library that compiles
# nothing of its own. Its public headers are include/umbra/<module>/, included
# as "umbra/<module>/<header>.h". A module sees its own headers and those of
# the modules in DEPENDS, which it links publicly, since its public headers
# include theirs: so it sees their dependencies' headers too. It includes
# only its own and those of DEPENDS, which `forge lint --only modules` checks.
# LINK names other (third-party) targets.
# EXCEPTIONS builds it as a bridge is built, with exceptions and RTTI and
# default visibility in Release: only the modules of render/frontend that
# include Hydra's or OpenUSD's headers, or catch what a dependency throws
# (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md). The files of
# other modules that reach oneTBB's headers keep the default visibility one
# by one, through umbra_keep_default_visibility.
#
#   umbra_add_bridge(<dependency> [LOADABLE] SOURCES <file>...
#                    [DEPENDS <module>...] [HEADERS <module>...]
#                    [LINK <target>...])
#
# Adds the bridge umbra_base_bridge_<dependency> (alias
# umbra::base::bridge::<dependency>) from src/base/bridge/<dependency>/, with
# headers in include/umbra/base/bridge/<dependency>/.
# It is built with exceptions and RTTI, and with default visibility in
# Release; see src/base/bridge/README.md. LOADABLE builds a bridge that only a
# loadable module links: it is position-independent, and sees the public
# headers of the modules in HEADERS but links none of them, as the loadable
# module does.
#
#   umbra_add_loadable_module(<target> SOURCES <file>... [HEADERS <module>...]
#                             [LINK <target>...])
#
# Adds a shared library that umbra loads at run time with dlopen (a CMake
# MODULE library, lib<target>.so unless OUTPUT_NAME is set). It sees the public
# headers of the modules in HEADERS but links none of them, since they are not
# position-independent; LINK names other targets: third-party ones, and the
# LOADABLE bridges. Only symbols marked [[gnu::visibility("default")]] are
# exported, and the symbols of the static libraries it links stay hidden.
# The modules in HEADERS, and those whose sources it compiles, are its edges
# of the module graph: `forge lint --only modules` holds them to the rules a
# link is held to.
#
#   umbra_add_executable(<name> SOURCES <file>... [DEPENDS <module>...])
#
# Adds an executable linked against the given modules.
#
#   umbra_add_test(<name> [FUZZTEST] [RUN_SERIAL] SOURCES <file>...
#                  [DEPENDS <module>...] [LABELS <label>...]
#                  [TIMEOUT <seconds>] [RESOURCE_LOCK <resource>])
#
# Adds a GoogleTest executable registered with CTest, its tests carrying the
# given CTest labels. Its main() (tests/main.cc) configures the
# floating-point state of the thread before running the tests. FUZZTEST
# links FuzzTest, for the executable's property tests (FUZZ_TEST), which its
# main() registers as GoogleTest tests; they run in FuzzTest's unit-test
# mode, from the seed CTest sets for every test, FUZZTEST_PRNG_SEED. Only
# tests link FuzzTest. Tests that
# need a GPU carry the label "gpu": the test presets leave them out, and
# `python3 -m forge check --label gpu` runs only them (see CMakePresets.json).
# Each test has the time limit of its test preset, or TIMEOUT seconds when its
# tests legitimately need more, with a comment saying why; one that runs past it
# gets UMBRA_TEST_TIMEOUT_SIGNAL, on which main() prints the stacks of its
# threads, and is killed UMBRA_TEST_STACKS_SECONDS later.
# CTest runs the tests in parallel. The tests of an executable that share a
# resource, such as a file or a device, name it in RESOURCE_LOCK: tests that
# lock the same resource run one at a time. The "gpu" tests lock "gpu", and
# no other. The tests of a RUN_SERIAL executable run alone, with no
# other test beside them. Either comes with a comment saying why.
#
#   umbra_add_test_support(<module> SOURCES <file>... [DEPENDS <module>...])
#
# Adds the static library umbra_<module>_test_support from sources under
# tests/<module>/, named by the module's path as its target is: a test double
# or helper that the tests of several modules, or the benchmarks, share, such
# as the transport in memory of network/transport. Its
# headers are included by name, from tests/<module>/. Only tests and
# benchmarks link it: no code in src/, include/ or apps/ exists only for the
# tests (Testing policy in CONTRIBUTING.md), and `forge lint --only modules`
# fails when any other target reaches it.
#
#   umbra_add_benchmark(<name> [SOURCES <file>...] [DEPENDS <module>...])
#
# Adds a Google Benchmark executable, in bin/ of the build tree, beside
# umbra, so that it finds the GPU module as umbra does. Its main()
# (bench/main.cc) configures the floating-point state of the thread,
# records the machine and the build in the context of the results, counts
# allocations and runs the benchmarks with umbra's defaults; it links the
# shared fixtures and helpers of bench/ (umbra_benchmark_support).
# Only bench/CMakeLists.txt, which defines both, calls it.
#
#   umbra_keep_default_visibility(<target> <file>...)
#
# Compiles the given sources of a target with the default visibility in
# Release, while the target's other sources keep hidden visibility: the
# files whose includes reach oneTBB's headers, directly or through umbra's
# own or OpenUSD's (see UmbraCompiler.cmake). It is called in the CMakeLists.txt that
# defines the target, after it, with the files relative to that directory.
# `forge lint --only visibility` fails a file that reaches oneTBB and is not
# marked, and a mark that is not needed. A bridge, and a target built with
# exceptions, keep the default visibility for every file already.

include_guard(GLOBAL)

find_package(TBB 2023 CONFIG REQUIRED COMPONENTS tbb)

set(UMBRA_MODULE_INCLUDE_ROOT "${PROJECT_BINARY_DIR}/module-include")

# The edges of the module graph that link nothing, which CMake's --graphviz
# leaves out: a loadable module or a LOADABLE bridge sees the headers of the
# modules in its HEADERS, and a loadable module compiles the sources of other
# modules, without linking them. The configure writes them one per line,
# "<target> <module's target>", and `forge lint --only modules` checks them
# with the graph.
set(UMBRA_UNLINKED_EDGES "${PROJECT_BINARY_DIR}/unlinked-edges.txt")
file(WRITE "${UMBRA_UNLINKED_EDGES}" "")

# Applies the project settings to a target.
function(umbra_apply_settings target)
  umbra_apply_compiler_settings(${target})
  umbra_apply_warnings(${target})
  umbra_apply_safety(${target})
  umbra_apply_sanitizers(${target})
  umbra_apply_hardening(${target})
  umbra_apply_coverage(${target})
  umbra_record_precompiled_headers(${target})
endfunction()

# Converts module names to their targets.
function(umbra_module_targets out)
  list(TRANSFORM ARGN PREPEND "umbra::" OUTPUT_VARIABLE targets)
  set(${out} ${targets} PARENT_SCOPE)
endfunction()

# Defines a static module library. <header_dir> is the module's directory
# under include/umbra/; it is exposed alone, through a link under the build
# tree, so that no other module's headers are visible by accident.
function(umbra_define_module target alias header_dir)
  cmake_parse_arguments(PARSE_ARGV 3 arg "" "" "SOURCES;DEPENDS;LINK")
  set(include_root "${UMBRA_MODULE_INCLUDE_ROOT}/${target}")
  set(include_link "${include_root}/umbra/${header_dir}")
  cmake_path(GET include_link PARENT_PATH include_parent)
  file(MAKE_DIRECTORY "${include_parent}")
  file(CREATE_LINK "${PROJECT_SOURCE_DIR}/include/umbra/${header_dir}"
       "${include_link}" SYMBOLIC)

  umbra_module_targets(dependencies ${arg_DEPENDS})
  if(NOT arg_SOURCES)
    # Header-only: its includers compile it, with their own settings.
    add_library(${target} INTERFACE)
    add_library(${alias} ALIAS ${target})
    target_include_directories(${target} INTERFACE "${include_root}")
    umbra_map_coverage_headers(${target} INTERFACE "${include_root}")
    target_link_libraries(${target} INTERFACE ${dependencies} ${arg_LINK})
    return()
  endif()
  add_library(${target} STATIC ${arg_SOURCES})
  add_library(${alias} ALIAS ${target})
  target_include_directories(${target} PUBLIC "${include_root}")
  umbra_map_coverage_headers(${target} PUBLIC "${include_root}")
  target_link_libraries(${target} PUBLIC ${dependencies} TBB::tbb ${arg_LINK})
  umbra_apply_settings(${target})
endfunction()

# Builds a target with exceptions and RTTI. The library's classes are those
# of its shared objects, so the target keeps their default visibility (see
# UmbraCompiler.cmake).
function(umbra_enable_exceptions target)
  target_compile_options(${target} PRIVATE -fexceptions -frtti
                         $<$<CONFIG:Release>:-fvisibility=default>)
endfunction()

function(umbra_keep_default_visibility target)
  set_property(SOURCE ${ARGN} TARGET_DIRECTORY ${target} APPEND PROPERTY
               COMPILE_OPTIONS "$<$<CONFIG:Release>:-fvisibility=default>")
endfunction()

function(umbra_add_module module)
  if(module MATCHES "^base/bridge(/|$)")
    message(FATAL_ERROR "use umbra_add_bridge for the bridges")
  endif()
  cmake_parse_arguments(PARSE_ARGV 1 arg "EXCEPTIONS" "" "SOURCES;DEPENDS;LINK")
  string(REPLACE "/" "_" name "${module}")
  string(REPLACE "/" "::" alias "${module}")
  umbra_define_module(umbra_${name} umbra::${alias} ${module}
                      SOURCES ${arg_SOURCES} DEPENDS ${arg_DEPENDS}
                      LINK ${arg_LINK})
  if(arg_EXCEPTIONS)
    umbra_enable_exceptions(umbra_${name})
  endif()
  if(arg_SOURCES)
    umbra_add_coverage_object(umbra_${name})
  endif()
endfunction()

# Lets `target` see, in `scope`, the public headers of the modules after
# it, without linking them.
function(umbra_see_headers target scope)
  foreach(module IN LISTS ARGN)
    string(REPLACE "/" "_" name "${module}")
    set(include_root "${UMBRA_MODULE_INCLUDE_ROOT}/umbra_${name}")
    target_include_directories(${target} ${scope} "${include_root}")
    umbra_map_coverage_headers(${target} ${scope} "${include_root}")
  endforeach()
endfunction()

# Records an unlinked edge from `target` to each module after it.
function(umbra_record_unlinked_edges target)
  foreach(module IN LISTS ARGN)
    string(REPLACE "/" "_" name "${module}")
    file(APPEND "${UMBRA_UNLINKED_EDGES}" "${target} umbra_${name}\n")
  endforeach()
endfunction()

function(umbra_add_bridge dependency)
  cmake_path(GET CMAKE_CURRENT_SOURCE_DIR PARENT_PATH parent)
  if(NOT parent STREQUAL "${PROJECT_SOURCE_DIR}/src/base/bridge")
    message(FATAL_ERROR "a bridge lives in src/base/bridge/<dependency>")
  endif()
  cmake_parse_arguments(PARSE_ARGV 1 arg "LOADABLE" ""
                        "SOURCES;DEPENDS;HEADERS;LINK")
  if(arg_HEADERS AND NOT arg_LOADABLE)
    message(FATAL_ERROR "only a LOADABLE bridge sees HEADERS: link DEPENDS")
  endif()
  set(target umbra_base_bridge_${dependency})
  umbra_define_module(${target} umbra::base::bridge::${dependency}
                      base/bridge/${dependency}
                      SOURCES ${arg_SOURCES} DEPENDS ${arg_DEPENDS}
                      LINK ${arg_LINK})
  umbra_enable_exceptions(${target})
  if(arg_LOADABLE)
    set_target_properties(${target} PROPERTIES POSITION_INDEPENDENT_CODE ON)
    umbra_see_headers(${target} PUBLIC ${arg_HEADERS})
    umbra_record_unlinked_edges(${target} ${arg_HEADERS})
  endif()
endfunction()

# Records an unlinked edge from `target` to each module whose sources it
# compiles. A source's module is the innermost directory under src/ that
# holds it and has a CMakeLists.txt. Sources in the target's own directory,
# or outside src/, record none.
function(umbra_record_compiled_modules target)
  set(source_root "${PROJECT_SOURCE_DIR}/src")
  foreach(source IN LISTS ARGN)
    cmake_path(ABSOLUTE_PATH source BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
               NORMALIZE OUTPUT_VARIABLE path)
    cmake_path(IS_PREFIX CMAKE_CURRENT_SOURCE_DIR "${path}" NORMALIZE is_own)
    cmake_path(IS_PREFIX source_root "${path}" NORMALIZE in_source_root)
    if(is_own OR NOT in_source_root)
      continue()
    endif()
    cmake_path(GET path PARENT_PATH directory)
    while(NOT EXISTS "${directory}/CMakeLists.txt"
          AND NOT directory STREQUAL source_root)
      cmake_path(GET directory PARENT_PATH directory)
    endwhile()
    cmake_path(RELATIVE_PATH directory BASE_DIRECTORY "${source_root}"
               OUTPUT_VARIABLE module)
    umbra_record_unlinked_edges(${target} ${module})
  endforeach()
endfunction()

function(umbra_add_loadable_module target)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;HEADERS;LINK")
  add_library(${target} MODULE ${arg_SOURCES})
  umbra_see_headers(${target} PRIVATE ${arg_HEADERS})
  umbra_record_unlinked_edges(${target} ${arg_HEADERS})
  umbra_record_compiled_modules(${target} ${arg_SOURCES})
  target_link_libraries(${target} PRIVATE TBB::tbb ${arg_LINK})
  set_target_properties(${target} PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
  # The sanitizer runtimes live in the executable, so a sanitized module has
  # undefined symbols until it is loaded.
  target_link_options(${target} PRIVATE
    -Wl,--exclude-libs,ALL
    $<$<NOT:$<BOOL:${UMBRA_SANITIZER}>>:-Wl,--no-undefined>)
  umbra_apply_settings(${target})
endfunction()

function(umbra_add_executable name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;DEPENDS")
  add_executable(${name} ${arg_SOURCES})
  umbra_module_targets(dependencies ${arg_DEPENDS})
  target_link_libraries(${name} PRIVATE ${dependencies})
  umbra_apply_settings(${name})
endfunction()

# The signal CTest sends a test that passes its timeout, on which its main()
# (tests/main.cc) prints the stacks of its threads.
set(UMBRA_TEST_TIMEOUT_SIGNAL SIGUSR1)
# The seconds a test that ran past its timeout has to print the stacks of
# its threads with lldb before CTest kills it; CTest accepts less than 60.
set(UMBRA_TEST_STACKS_SECONDS 50)

# The seed of every property test's inputs, FuzzTest's encoding of the bytes
# "umbra property tests": a fixed seed, so that a property test draws the
# same sequence of inputs on every run of the same build (a slower run
# only checks fewer of them), and a failure is never a flake.
set(UMBRA_TEST_FUZZTEST_SEED dW1icmEgcHJvcGVydHkgdGVzdHM)

# Defines the object library of a test executable's main(): umbra_test_main,
# or with FUZZTEST umbra_test_main_fuzztest, which also registers the
# property tests and links FuzzTest.
function(umbra_define_test_main target)
  cmake_parse_arguments(PARSE_ARGV 1 arg "FUZZTEST" "" "")
  if(TARGET ${target})
    return()
  endif()
  find_package(GTest CONFIG REQUIRED)
  add_library(${target} OBJECT "${PROJECT_SOURCE_DIR}/tests/main.cc")
  target_link_libraries(${target} PUBLIC GTest::gtest umbra::base::core
                                         umbra::base::thread)
  umbra_apply_settings(${target})
  target_compile_definitions(${target} PRIVATE
    UMBRA_TEST_TIMEOUT_SIGNAL=${UMBRA_TEST_TIMEOUT_SIGNAL})
  if(arg_FUZZTEST)
    find_package(fuzztest CONFIG REQUIRED)
    target_link_libraries(${target} PUBLIC fuzztest::fuzztest
                                           fuzztest::init_fuzztest)
    target_compile_definitions(${target} PRIVATE UMBRA_TEST_FUZZTEST)
  endif()
endfunction()

function(umbra_add_test name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "FUZZTEST;RUN_SERIAL"
                        "TIMEOUT;RESOURCE_LOCK" "SOURCES;DEPENDS;LABELS")
  include(GoogleTest)
  if(arg_FUZZTEST)
    set(main umbra_test_main_fuzztest)
    umbra_define_test_main(${main} FUZZTEST)
  else()
    set(main umbra_test_main)
    umbra_define_test_main(${main})
  endif()
  umbra_add_executable(${name} SOURCES ${arg_SOURCES} DEPENDS ${arg_DEPENDS})
  target_link_libraries(${name} PRIVATE ${main})
  # Without a TIMEOUT, the test preset's applies. Every test runs with the
  # environment umbra requires, whatever the shell holds: OpenUSD reads
  # USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY as its libraries load
  # (Determinism in docs/architecture.md), without the banner OpenUSD prints
  # for a setting the environment overrides; and the property tests draw
  # their inputs from the fixed seed above.
  set(properties TIMEOUT_SIGNAL_NAME ${UMBRA_TEST_TIMEOUT_SIGNAL}
                 TIMEOUT_SIGNAL_GRACE_PERIOD ${UMBRA_TEST_STACKS_SECONDS})
  if(arg_TIMEOUT)
    list(APPEND properties TIMEOUT ${arg_TIMEOUT})
  endif()
  # The GPU tests run one at a time. Each holds a CUDA context, and under
  # compute-sanitizer a large share of the GPU's memory. A test holds one
  # lock at most: gtest_discover_tests would split a list of them. So a GPU
  # test names no other lock.
  if("gpu" IN_LIST arg_LABELS)
    if(arg_RESOURCE_LOCK AND NOT arg_RESOURCE_LOCK STREQUAL "gpu")
      message(FATAL_ERROR "${name}: a gpu test locks gpu, and no other")
    endif()
    set(arg_RESOURCE_LOCK gpu)
  endif()
  if(arg_RESOURCE_LOCK)
    list(APPEND properties RESOURCE_LOCK ${arg_RESOURCE_LOCK})
  endif()
  if(arg_RUN_SERIAL)
    list(APPEND properties RUN_SERIAL TRUE)
  endif()
  # The environment is a list whose ';' are escaped and which is passed as
  # one quoted argument: gtest_discover_tests writes each element of a list
  # that reaches it otherwise as a property of its own, and the test would
  # get the first variable alone, and lose every property after it, its
  # labels included. The labels stay one argument, a list, as LABELS takes
  # them.
  set(environment
      "USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1\;TF_ENV_SETTING_ALERTS_ENABLED=0\;FUZZTEST_PRNG_SEED=${UMBRA_TEST_FUZZTEST_SEED}")
  if(arg_LABELS)
    gtest_discover_tests(${name} DISCOVERY_MODE PRE_TEST
                         PROPERTIES ${properties} ENVIRONMENT "${environment}"
                                    LABELS "${arg_LABELS}")
  else()
    gtest_discover_tests(${name} DISCOVERY_MODE PRE_TEST
                         PROPERTIES ${properties}
                                    ENVIRONMENT "${environment}")
  endif()
  umbra_add_coverage_object(${name})
endfunction()

function(umbra_add_test_support module)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;DEPENDS")
  set(directory "${PROJECT_SOURCE_DIR}/tests/${module}")
  if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL directory)
    message(FATAL_ERROR "test support lives in tests/<module>")
  endif()
  string(REPLACE "/" "_" name "${module}")
  set(target umbra_${name}_test_support)
  add_library(${target} STATIC ${arg_SOURCES})
  target_include_directories(${target} PUBLIC "${directory}")
  umbra_module_targets(dependencies ${arg_DEPENDS})
  target_link_libraries(${target} PUBLIC ${dependencies})
  umbra_apply_settings(${target})
endfunction()

function(umbra_add_benchmark name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;DEPENDS")
  # main.cc's object is a source of its own, so that an executable whose
  # module has no case yet still builds.
  umbra_add_executable(${name}
                       SOURCES $<TARGET_OBJECTS:umbra_benchmark_main>
                               ${arg_SOURCES}
                       DEPENDS ${arg_DEPENDS})
  target_link_libraries(${name} PRIVATE umbra_benchmark_support)
  set_target_properties(${name} PROPERTIES
                        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
endfunction()
