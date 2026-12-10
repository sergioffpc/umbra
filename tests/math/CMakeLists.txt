# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(umbra_math_tests SOURCES direction_test.cc spaces_test.cc
               transform_test.cc
               DEPENDS math)
