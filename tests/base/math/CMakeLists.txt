# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The input domains of the math types, which the property tests of every
# module that computes with them share (umbra_add_test_support).
# FUZZTEST: a transform's inverse is checked as a property test.

umbra_add_test_support(
  base/math
  SOURCES
  property_domains.cc
  DEPENDS
  base::core
  base::math
  base::quantity)
find_package(fuzztest CONFIG REQUIRED)
target_link_libraries(umbra_base_math_test_support PUBLIC fuzztest::fuzztest)

umbra_add_test(
  umbra_base_math_tests
  FUZZTEST
  SOURCES
  box_test.cc
  decomposition_test.cc
  direction_test.cc
  plane_test.cc
  projection_test.cc
  random_test.cc
  ray_test.cc
  reach_test.cc
  rotation_test.cc
  scalar_test.cc
  spaces_test.cc
  transform_test.cc
  trigonometry_test.cc
  DEPENDS
  base::core
  base::math
  base::quantity)
target_link_libraries(umbra_base_math_tests PRIVATE
                      umbra_base_math_test_support)
