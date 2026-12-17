# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# The input domains of the math types, which the property tests of every
# module that computes with them share.
umbra_add_test_support(math SOURCES property_domains.cc DEPENDS math)
find_package(fuzztest CONFIG REQUIRED)
target_link_libraries(umbra_math_test_support PUBLIC fuzztest::fuzztest)

# FUZZTEST: a transform's inverse is checked as a property test.
umbra_add_test(umbra_math_tests FUZZTEST SOURCES box_test.cc
               decomposition_test.cc direction_test.cc plane_test.cc
               projection_test.cc random_test.cc ray_test.cc
               reach_test.cc rotation_test.cc scalar_test.cc spaces_test.cc
               transform_test.cc trigonometry_test.cc
               DEPENDS math)
target_link_libraries(umbra_math_tests PRIVATE umbra_math_test_support)
