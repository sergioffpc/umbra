# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Tests of the umbra program itself, which run it as processes. The cluster
# test needs a network namespace with an interface that has multicast, so it
# carries the label `cluster`, which the test presets leave out; it runs
# with `python3 -m forge check-cluster`.

umbra_add_test(umbra_app_cluster_tests SOURCES cluster_test.cc
               DEPENDS core ext::oiio
               LABELS cluster)
target_compile_definitions(
  umbra_app_cluster_tests PRIVATE UMBRA_TEST_BINARY="$<TARGET_FILE:umbra>"
  UMBRA_TEST_SCENE="${CMAKE_CURRENT_SOURCE_DIR}/cluster_scene.usda")
add_dependencies(umbra_app_cluster_tests umbra)
