# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The tests of how umbra presents the diagnostics core reports: the log's
# lines and the progress lines on stderr (apps/umbra/log_output.h,
# apps/umbra/progress_output.h). The rest of apps/umbra is tested end to
# end (tests/end_to_end/).

umbra_add_test(umbra_app_tests SOURCES log_output_test.cc
               progress_output_test.cc DEPENDS core)
target_link_libraries(umbra_app_tests PRIVATE umbra_app_diagnostics)
