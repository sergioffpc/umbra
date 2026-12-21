# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The tests of how umbra presents the diagnostics base reports: the log's
# lines and the progress lines on stderr (apps/umbra/log_output.h,
# apps/umbra/progress_output.h), and the relay of a forked render node's
# stderr (apps/umbra/stderr_relay.h). They also test how `umbra stats` reads a
# run's stats files and lays out their figures (apps/umbra/stats_files.h,
# apps/umbra/stats_spread.h, apps/umbra/stats_view.h). The rest of
# apps/umbra is tested end to end (tests/end_to_end/).

umbra_add_test(umbra_app_tests SOURCES figure_marks_test.cc log_output_test.cc
               machine_lines_test.cc stderr_output_test.cc
               stderr_relay_test.cc progress_output_test.cc
               stats_files_test.cc stats_spread_test.cc stats_view_test.cc
               stats_compare_test.cc
               DEPENDS base::bridge::json base::core base::diagnostic
                       base::identity base::machine base::quantity
                       coordinator::directory)
target_link_libraries(umbra_app_tests PRIVATE umbra_app_diagnostics
                                              umbra_app_stats)
