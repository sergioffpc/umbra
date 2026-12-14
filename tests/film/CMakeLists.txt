# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# FUZZTEST: checked as property tests too, over the domains of
# tests/math/property_domains.h.
umbra_add_test(umbra_film_tests FUZZTEST SOURCES accumulation_test.cc
               pixel_filter_test.cc DEPENDS device film math)
# The chi-square test, which the integrator's test support owns, checks the
# filter's sampling as it checks every sampling routine.
target_link_libraries(umbra_film_tests PRIVATE umbra_integrator_test_support
                                               umbra_math_test_support)
