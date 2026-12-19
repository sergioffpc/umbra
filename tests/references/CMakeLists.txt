# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The reference image tests: each scene of this directory, <scene>.usda,
# rendered by the built umbra executable and compared with its reference,
# <scene>.exr, within a tolerance (reference_image.h). A failure writes the
# render, the reference and their difference under REFERENCE_FAILURES, in
# the build tree. umbra_write_references renders each scene again and
# rewrites its reference; only `python3 -m forge check --references` runs
# it, with the release preset.

set(REFERENCE_FAILURES "${PROJECT_BINARY_DIR}/reference-failures")
set(reference_sources reference_image.cc reference_scene.cc)
set(reference_definitions
    UMBRA_EXECUTABLE="$<TARGET_FILE:umbra>"
    UMBRA_REFERENCES_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

umbra_add_test(
  umbra_reference_tests
  SOURCES
  reference_image_test.cc
  reference_test.cc
  ${reference_sources}
  DEPENDS
  base::bridge::oiio
  base::core)
target_compile_definitions(
  umbra_reference_tests
  PRIVATE ${reference_definitions}
          UMBRA_REFERENCE_FAILURES="${REFERENCE_FAILURES}")
add_dependencies(umbra_reference_tests umbra)

umbra_add_executable(
  umbra_write_references
  SOURCES
  write_references.cc
  ${reference_sources}
  DEPENDS
  base::bridge::oiio
  base::core)
target_compile_definitions(umbra_write_references
                           PRIVATE ${reference_definitions})
add_dependencies(umbra_write_references umbra)
