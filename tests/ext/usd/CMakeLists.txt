# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The OpenUSD bridge's tests, on stages built in memory: they link OpenUSD's
# Sdf and Usd, whose headers need RTTI, and so are built as the bridge is.

find_package(pxr CONFIG REQUIRED)

umbra_add_test(umbra_ext_usd_tests SOURCES render_settings_test.cc DEPENDS
               ext::usd)
target_link_libraries(umbra_ext_usd_tests PRIVATE sdf usd work)
umbra_enable_exceptions(umbra_ext_usd_tests)
