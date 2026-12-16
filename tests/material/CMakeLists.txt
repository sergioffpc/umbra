# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(umbra_material_tests SOURCES base_color_test.cc lambert_test.cc
               DEPENDS device material math spectrum)
# The reciprocity test comes from the integrator's test support.
target_link_libraries(umbra_material_tests
                      PRIVATE umbra_integrator_test_support)
