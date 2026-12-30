# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# umbra goes to bin/ of the build tree, so that it finds the GPU module in
# lib/ as it does when installed.

# Abseil's symbolizer, which names the frames of the crash report and the
# thread stacks (stack_trace.h); umbra links nothing else of Abseil.
find_package(absl CONFIG REQUIRED)

# How umbra presents the diagnostics base reports: the log's lines, the
# progress lines and the stderr writer they share
# (docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md), and the
# relay that writes a forked render node's stderr through that writer. A
# library of its own, so that tests/umbra/ checks the presentation.
add_library(umbra_app_diagnostics STATIC figure_marks.cc log_output.cc
                                         machine_lines.cc node_shares.cc
                                         progress_output.cc
                                         stderr_output.cc stderr_relay.cc)
target_include_directories(umbra_app_diagnostics PUBLIC
                           "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(umbra_app_diagnostics PUBLIC
                      umbra::base::core
                      umbra::base::diagnostic
                      umbra::base::machine
                      umbra::base::quantity
                      umbra::base::thread)
umbra_apply_settings(umbra_app_diagnostics)

# How `umbra stats` joins the stats files of a scene's runs and lays out their
# figures (docs/adr/0081-umbra-stats-takes-the-scene.md). A library of its own,
# so that tests/umbra/ checks the text.
add_library(umbra_app_stats STATIC stats_change.cc stats_compare.cc
                                   stats_denoise.cc stats_fields.cc stats_files.cc
                                   stats_findings.cc stats_guiding.cc
                                   stats_hints.cc stats_io.cc stats_marks.cc
                                   stats_movies.cc stats_spread.cc stats_view.cc)
target_include_directories(umbra_app_stats PUBLIC
                           "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(umbra_app_stats PUBLIC
                      umbra_app_diagnostics
                      umbra::base::bridge::json
                      umbra::base::core
                      umbra::base::diagnostic
                      umbra::base::identity
                      umbra::base::quantity
                      umbra::contract::metric
                      umbra::coordinator::directory
                      umbra::coordinator::run
                      umbra::denoise
                      umbra::movie)
umbra_apply_settings(umbra_app_stats)

# What the machine has for a render, and how umbra lists it: the hardware
# that devices.h reads, and the text and the JSON of `umbra devices`
# (device_listing.h). A library of its own, so that tests/umbra/ checks the
# JSON.
add_library(umbra_app_devices STATIC device_listing.cc devices.cc)
target_include_directories(umbra_app_devices PUBLIC
                           "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(umbra_app_devices PUBLIC
                      umbra::base::bridge::embree
                      umbra::base::bridge::json
                      umbra::base::bridge::osl
                      umbra::base::core
                      umbra::base::identity
                      umbra::base::machine
                      umbra::base::quantity
                      umbra::contract::metric
                      umbra::device::cpu
                      umbra::device::gpu
                      umbra::device::pipeline)
umbra_apply_settings(umbra_app_devices)

umbra_add_executable(umbra
                     SOURCES main.cc bash_completion.cc
                             command_line.cc
                             commands/check.cc commands/check_json.cc
                             commands/command.cc commands/completion.cc
                             commands/denoise.cc commands/encode.cc
                             commands/help.cc commands/join.cc
                             commands/list_devices.cc commands/render.cc
                             commands/render_request.cc commands/run_plan.cc
                             commands/stats.cc commands/version.cc
                             cpu_check.cc crash_report.cc
                             movies.cc node_stage.cc stop_signals.cc
                             stack_trace.cc stats_report.cc tev.cc
                             thread_stacks.cc
                     DEPENDS base::bridge::embree base::bridge::ffmpeg
                             base::bridge::json base::bridge::mdns
                             base::bridge::ocio base::bridge::oidn
                             base::bridge::oiio base::bridge::openpgl
                             base::bridge::opensubdiv base::bridge::openvdb
                             base::bridge::osl
                             base::bridge::sodium base::bridge::usd base::core
                             base::diagnostic base::identity base::machine
                             base::math base::quantity base::thread
                             contract::metric
                             contract::pass
                             contract::product contract::stage_digest
                             contract::stage_identity
                             coordinator::checkpoint coordinator::directory
                             coordinator::image coordinator::run denoise
                             device::cpu
                             device::gpu device::pipeline movie
                             render::frontend::subdivision
                             network::discovery network::protocol
                             network::service network::transport
                             render::frontend::delegate
                             render::frontend::session)
# The CPU check runs before anything else, on any CPU of the target
# (cpu_check.cc): the last -march wins over the one of every
# build.
set_source_files_properties(cpu_check.cc PROPERTIES
                            COMPILE_OPTIONS
                              "-march=${UMBRA_ARCH_BASELINE}"
                            COMPILE_DEFINITIONS "UMBRA_ARCH=\"${UMBRA_ARCH}\"")
target_include_directories(umbra PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(umbra PRIVATE absl::symbolize umbra_app_devices
                                    umbra_app_diagnostics umbra_app_stats)
set_target_properties(umbra PROPERTIES
                      RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
if(UMBRA_GPU_ENABLED)
  add_dependencies(umbra umbra_device_gpu_backend)
endif()
