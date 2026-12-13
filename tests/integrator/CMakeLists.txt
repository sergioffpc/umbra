# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(umbra_integrator_tests SOURCES placeholder_test.cc
               DEPENDS camera device film integrator light math sampling)
