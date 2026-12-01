# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Tests of the umbra program: of its own sources, built into the test from
# apps/umbra, and of the program itself, run as processes. The cluster
# test needs a network namespace with an interface that has multicast, so it
# carries the label `cluster`, which the test presets leave out; it runs
# with `python3 -m forge check --label cluster`.

umbra_add_test(umbra_app_cluster_tests SOURCES cluster_test.cc
               DEPENDS core ext::oiio
               LABELS cluster)
target_compile_definitions(
  umbra_app_cluster_tests PRIVATE UMBRA_TEST_BINARY="$<TARGET_FILE:umbra>"
  UMBRA_TEST_SCENE="${CMAKE_CURRENT_SOURCE_DIR}/cluster_scene.usda")
add_dependencies(umbra_app_cluster_tests umbra)

# The files of a run's products, written by umbra render, run as a process,
# and read back.
umbra_add_test(umbra_app_render_products_tests
               SOURCES render_products_test.cc
               DEPENDS core ext::oiio)
target_compile_definitions(
  umbra_app_render_products_tests PRIVATE
  UMBRA_TEST_BINARY="$<TARGET_FILE:umbra>"
  UMBRA_TEST_SCENE="${CMAKE_CURRENT_SOURCE_DIR}/render_products_scene.usda")
add_dependencies(umbra_app_render_products_tests umbra)

set(app_dir "${PROJECT_SOURCE_DIR}/apps/umbra")
umbra_add_test(umbra_app_tests
               SOURCES checkpoint_test.cc resume_test.cc
                       "${app_dir}/checkpoint.cc"
                       "${app_dir}/resume.cc"
               DEPENDS core device ext::oiio)
target_include_directories(umbra_app_tests PRIVATE "${app_dir}")
# The delegate's headers declare the checkpoint's types; nothing of it is
# linked, so that no OpenUSD library loads into the test.
target_link_libraries(umbra_app_tests PRIVATE
                      "$<COMPILE_ONLY:umbra::delegate>")

# The tev display's packets. The display implements the delegate's Display,
# whose destructor the delegate defines, so the delegate is linked, as the
# tev benchmark links it; the test reaches nothing of OpenUSD.
umbra_add_test(umbra_app_tev_tests
               SOURCES tev_test.cc "${app_dir}/tev.cc"
                       "${app_dir}/channels.cc"
                       "${app_dir}/command_line.cc"
               DEPENDS core delegate device)
target_include_directories(umbra_app_tev_tests PRIVATE "${app_dir}")

# The bash completion, generated from umbra's tables and run by bash.
umbra_add_test(umbra_app_bash_completion_tests
               SOURCES bash_completion_test.cc
                       "${app_dir}/bash_completion.cc"
                       "${app_dir}/command_line.cc"
               DEPENDS core)
target_include_directories(umbra_app_bash_completion_tests PRIVATE
                           "${app_dir}")

# The parser of the command line, on umbra's own tables.
umbra_add_test(umbra_app_command_line_tests
               SOURCES command_line_test.cc "${app_dir}/command_line.cc"
               DEPENDS core)
target_include_directories(umbra_app_command_line_tests PRIVATE "${app_dir}")
