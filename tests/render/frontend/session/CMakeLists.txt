# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The render end to end, through the public Session on a CPU device. The
# tests compare the products it commits with those the coordinator node
# converts from what the OpenUSD bridge reads without Hydra. They also test
# the frames in progress, which hold OpenUSD's render passes. stage_render.h
# is the harness that other tests of a whole render share.

umbra_add_test(
  umbra_render_frontend_session_tests
  SOURCES
  frames_in_progress_test.cc
  full_gpu.cc
  learning_render_test.cc
  memory_hints_test.cc
  render_settings_reader_test.cc
  session_test.cc
  stage_render.cc
  DEPENDS
  base::bridge::embree
  base::bridge::ocio
  base::bridge::usd
  base::core
  base::diagnostic
  base::identity
  base::quantity
  contract::film
  contract::pass
  contract::prim
  contract::product
  contract::stage_digest
  contract::stage_identity
  coordinator::run
  device::cpu
  device::pipeline
  render::backend::spectrum
  render::frontend::delegate
  render::frontend::session
  render::frontend::subdivision)
target_link_libraries(umbra_render_frontend_session_tests PRIVATE
                      umbra_base_diagnostic_test_support
                      umbra_render_backend_integrator_test_support)
target_include_directories(umbra_render_frontend_session_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/render/frontend/session")
# OpenUSD's Work, whose concurrency the harness limits under ThreadSanitizer.
# OpenUSD's Sdf and Usd, through which the tests edit a stage between frames,
# and whose headers need RTTI: the tests are built as the session is.
find_package(pxr CONFIG REQUIRED)
target_link_libraries(umbra_render_frontend_session_tests PRIVATE work sdf usd)
umbra_enable_exceptions(umbra_render_frontend_session_tests)
# The device that runs out of memory derives from a device, and is built as the
# devices are, without exceptions and RTTI (full_gpu.h).
set_source_files_properties(
  full_gpu.cc TARGET_DIRECTORY umbra_render_frontend_session_tests
  PROPERTIES COMPILE_OPTIONS "-fno-exceptions;-fno-rtti")

# The render end to end on a GPU, against the same render on the CPU,
# through the GPU module of the build tree: it needs a GPU. It renders the
# example Cornell box, and compares the films by the integrator's test of
# two device films.
if(UMBRA_GPU_ENABLED)
  umbra_add_test(
    umbra_render_frontend_session_gpu_tests
    SOURCES
    session_gpu_test.cc
    stage_render.cc
    DEPENDS
    base::bridge::embree
    base::bridge::ocio
    base::bridge::usd
    base::core
    base::identity
    base::quantity
    contract::film
    contract::pass
    contract::product
    contract::stage_digest
    contract::stage_identity
    device::cpu
    device::gpu
    device::pipeline
    render::frontend::delegate
    render::frontend::session
    LABELS
    gpu)
  target_link_libraries(umbra_render_frontend_session_gpu_tests PRIVATE
                        umbra_render_backend_integrator_test_support)
  target_link_libraries(umbra_render_frontend_session_gpu_tests PRIVATE work)
  umbra_enable_exceptions(umbra_render_frontend_session_gpu_tests)
  target_compile_definitions(
    umbra_render_frontend_session_gpu_tests
    PRIVATE UMBRA_GPU_MODULE_PATH="$<TARGET_FILE:umbra_device_gpu_backend>"
            UMBRA_EXAMPLES_DIR="${PROJECT_SOURCE_DIR}/examples")
  add_dependencies(umbra_render_frontend_session_gpu_tests
                   umbra_device_gpu_backend)
endif()
