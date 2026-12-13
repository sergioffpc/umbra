# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The umbra executable as a user runs it, in processes of its own: the
# tests of apps/umbra, which glues the modules together, but for how it
# presents the diagnostics (tests/umbra/) and its CPU check
# (tests/cpu_check/). The tests take
# the executable's path from UMBRA_EXECUTABLE, and build it first.

umbra_add_test(
  umbra_end_to_end_tests
  SOURCES
  end_to_end_test.cc
  DEPENDS
  core
  ext::oiio
  TIMEOUT
  900)
# The executable, and the Alembic archive of the OpenUSD bridge's tests,
# tests/ext/usd/data/animated.abc, which a stage of these tests references.
target_compile_definitions(
  umbra_end_to_end_tests
  PRIVATE
    UMBRA_EXECUTABLE="$<TARGET_FILE:umbra>"
    UMBRA_TEST_ALEMBIC="${PROJECT_SOURCE_DIR}/tests/ext/usd/data/animated.abc")
add_dependencies(umbra_end_to_end_tests umbra)
