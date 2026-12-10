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
  dicing_test.cc
  frame_render_test.cc
  ies_tilt_test.cc
  motion_samples_test.cc
  subdivision_test.cc
  "${PROJECT_SOURCE_DIR}/src/delegate/dicing.cc"
  "${PROJECT_SOURCE_DIR}/src/delegate/frame_render.cc"
  "${PROJECT_SOURCE_DIR}/src/delegate/ies_tilt.cc"
  "${PROJECT_SOURCE_DIR}/src/delegate/motion_samples.cc"
  "${PROJECT_SOURCE_DIR}/src/delegate/subdivision.cc"
  "${PROJECT_SOURCE_DIR}/src/delegate/subdivision_tessellation.cc"
  "${PROJECT_SOURCE_DIR}/src/delegate/subdivision_topology.cc"
  DEPENDS
  device
  render)
target_include_directories(umbra_delegate_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/delegate")
umbra_see_headers(umbra_delegate_tests PRIVATE delegate)
target_link_libraries(umbra_delegate_tests PRIVATE OpenSubdiv::osdCPU
                      umbra_core_test_support)

# The render end to end, through the public Session on a CPU device, the
# products it commits against those the coordinator converts from what
# ext::usd reads without Hydra, and the frames in progress, which hold
# OpenUSD's render passes: they link the delegate whole, with OpenUSD, and so
# stand apart from the tests above, which build some of the delegate's
# sources themselves. stage_render.h is the harness other tests of a whole
# render share.
umbra_add_test(
  umbra_delegate_session_tests
  SOURCES
  frames_in_progress_test.cc
  render_settings_reader_test.cc
  session_test.cc
  stage_render.cc
  DEPENDS
  coordinator
  delegate
  device::cpu
  ext::embree
  ext::ocio
  ext::usd
  render)
# OpenUSD's Work, whose concurrency the harness limits under ThreadSanitizer.
find_package(pxr CONFIG REQUIRED)
target_link_libraries(umbra_delegate_session_tests PRIVATE work)
# OpenUSD's Sdf and Usd, through which the tests edit a stage between frames,
# and whose headers need RTTI: the tests are built as the delegate is.
target_link_libraries(umbra_delegate_session_tests PRIVATE sdf usd)
target_link_libraries(umbra_delegate_session_tests PRIVATE
                      umbra_core_test_support)
umbra_enable_exceptions(umbra_delegate_session_tests)
target_include_directories(umbra_delegate_session_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/delegate")
