# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(umbra_render_tests SOURCES buffer_layout_test.cc film_color_test.cc
               hints_test.cc
               outputs_test.cc render_vars_test.cc report_json_test.cc
               settings_products_test.cc
               stage_identity_test.cc
               DEPENDS
               render)
