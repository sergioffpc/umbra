# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The tests of three parts of apps/umbra. The rest of it is tested end to end
# (tests/end_to_end/).
#
# How umbra presents the diagnostics that base reports:
# - the log's lines (log_output.h) and the progress lines (progress_output.h);
# - the lines about the machine under a phase (machine_lines.h), and the mark
#   on a figure that holds the render back (figure_marks.h);
# - the one writer of stderr (stderr_output.h), and the relay of a forked
#   render node's stderr (stderr_relay.h).
#
# What `umbra devices --json` holds of the machine (device_listing.h).
#
# How `umbra stats` shows a run's figures:
# - the reading of its stats files (stats_files.h);
# - the spread of its frames' times (stats_spread.h), and the frames to look at
#   (stats_findings.h);
# - the text of its figures (stats_view.h), and of two runs compared
#   (stats_compare.h);
# - the section of the movies that `umbra encode` made (stats_movies.h), and
#   of the frames that `umbra denoise` denoised (stats_denoise.h).

umbra_add_test(umbra_app_tests SOURCES device_listing_test.cc
               figure_marks_test.cc log_output_test.cc
               machine_lines_test.cc stderr_output_test.cc
               stderr_relay_test.cc progress_output_test.cc
               stats_files_test.cc stats_findings_test.cc
               stats_spread_test.cc stats_view_test.cc
               stats_compare_test.cc stats_denoise_test.cc
               stats_movies_test.cc
               DEPENDS base::bridge::json base::core base::diagnostic
                       base::identity base::machine base::quantity
                       coordinator::directory contract::metric
                       denoise device::gpu movie)
target_link_libraries(umbra_app_tests PRIVATE umbra_app_devices
                                              umbra_app_diagnostics
                                              umbra_app_stats)
