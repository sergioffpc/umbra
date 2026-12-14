# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(umbra_light_tests SOURCES light_shapes_test.cc
               DEPENDS device light math)
