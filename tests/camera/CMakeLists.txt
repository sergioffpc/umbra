# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# FUZZTEST: checked as property tests too, over the domains of
# tests/math/property_domains.h and camera_domains.cc.
umbra_add_test(umbra_camera_tests FUZZTEST SOURCES camera_domains.cc
               camera_rays_test.cc frame_camera_test.cc
               DEPENDS camera device film math)
# The chi-square test, which the integrator's test support owns, checks the
# lens's sampling as it checks every sampling routine.
target_link_libraries(umbra_camera_tests PRIVATE umbra_integrator_test_support
                                                 umbra_math_test_support)
