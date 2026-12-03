# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The unit tests build the delegate's sources that hold no OpenUSD type
# themselves, rather than link the delegate and OpenUSD with it: they see its
# public headers without linking it.

find_package(OpenSubdiv 3.6 CONFIG REQUIRED)

umbra_add_test(
  umbra_delegate_tests
  SOURCES
  buffer_layout_test.cc
  dicing_test.cc
  frame_progress_test.cc
  frame_render_test.cc
  hints_test.cc
  ies_tilt_test.cc
  motion_samples_test.cc
  render_vars_test.cc
  subdivision_test.cc
  "${PROJECT_SOURCE_DIR}/src/delegate/buffer_layout.cc"
  "${PROJECT_SOURCE_DIR}/src/delegate/dicing.cc"
  "${PROJECT_SOURCE_DIR}/src/delegate/frame_progress.cc"
  "${PROJECT_SOURCE_DIR}/src/delegate/frame_render.cc"
  "${PROJECT_SOURCE_DIR}/src/delegate/hints.cc"
  "${PROJECT_SOURCE_DIR}/src/delegate/ies_tilt.cc"
  "${PROJECT_SOURCE_DIR}/src/delegate/motion_samples.cc"
  "${PROJECT_SOURCE_DIR}/src/delegate/subdivision.cc"
  DEPENDS
  device)
target_include_directories(umbra_delegate_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/delegate")
umbra_see_headers(umbra_delegate_tests PRIVATE delegate)
target_link_libraries(umbra_delegate_tests PRIVATE OpenSubdiv::osdCPU)

# The render end to end, through the public Session on a CPU device, the
# render settings it commits against those ext::usd reads without Hydra, and
# the frames in progress, which hold OpenUSD's render passes: they link the
# delegate whole, with OpenUSD, and so stand apart from the tests above,
# which build some of the delegate's sources themselves. stage_render.h is
# the harness other tests of a whole render share.
umbra_add_test(
  umbra_delegate_session_tests
  SOURCES
  frames_in_progress_test.cc
  render_settings_reader_test.cc
  session_test.cc
  stage_render.cc
  DEPENDS
  delegate
  device::cpu
  ext::embree
  ext::ocio
  ext::usd)
# OpenUSD's Work, whose concurrency the harness limits under ThreadSanitizer.
find_package(pxr CONFIG REQUIRED)
target_link_libraries(umbra_delegate_session_tests PRIVATE work)
# OpenUSD's Sdf and Usd, through which the tests edit a stage between frames,
# and whose headers need RTTI: the tests are built as the delegate is.
target_link_libraries(umbra_delegate_session_tests PRIVATE sdf usd)
umbra_enable_exceptions(umbra_delegate_session_tests)
target_include_directories(umbra_delegate_session_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/delegate")

# Several frames rendered end to end on devices that move ahead, some of them
# the tests' own: built without RTTI, as the devices they derive from, so it
# stands apart from the session's tests, built as the delegate is.
umbra_add_test(
  umbra_delegate_frames_tests
  SOURCES
  frames_ahead_test.cc
  stage_render.cc
  DEPENDS
  delegate
  device::cpu
  ext::embree
  ext::ocio
  ext::usd)
target_link_libraries(umbra_delegate_frames_tests PRIVATE work)

# A render shown on a display, on a device of the test's own: built without
# RTTI, as the device it derives from, as the frames' tests are.
umbra_add_test(
  umbra_delegate_display_tests
  SOURCES
  display_test.cc
  stage_render.cc
  DEPENDS
  delegate
  device::cpu
  ext::embree
  ext::ocio
  ext::usd)
target_link_libraries(umbra_delegate_display_tests PRIVATE work)
