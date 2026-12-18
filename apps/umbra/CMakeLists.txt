# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# umbra goes to bin/ of the build tree, so that it finds the GPU module in
# lib/ as it does when installed.

# Abseil's symbolizer, which names the frames of the crash report and the
# thread stacks (stack_trace.h); umbra links nothing else of Abseil.
find_package(absl CONFIG REQUIRED)

# How umbra presents the diagnostics core reports: the log's lines, the
# progress lines and the stderr writer they share
# (docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md). A
# library of its own, so that tests/umbra/ checks the presentation.
add_library(umbra_app_diagnostics STATIC figure_marks.cc log_output.cc
                                         machine_lines.cc
                                         progress_output.cc
                                         stderr_output.cc)
target_include_directories(umbra_app_diagnostics PUBLIC
                           "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(umbra_app_diagnostics PUBLIC umbra::core)
umbra_apply_settings(umbra_app_diagnostics)

# How `umbra stats` reads a run's stats files and lays out their figures
# (docs/adr/0073-umbra-stats-shows-a-runs-report.md). A library of its own,
# so that tests/umbra/ checks the text.
add_library(umbra_app_stats STATIC stats_compare.cc stats_fields.cc stats_files.cc
                                   stats_io.cc
                                   stats_view.cc)
target_include_directories(umbra_app_stats PUBLIC
                           "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(umbra_app_stats PUBLIC umbra::core umbra::coordinator
                                             umbra::render
                                             umbra::ext::json)
umbra_apply_settings(umbra_app_stats)

umbra_add_executable(umbra
                     SOURCES main.cc bash_completion.cc
                             command_line.cc
                             commands/command.cc commands/completion.cc
                             commands/encode.cc
                             commands/help.cc commands/join.cc
                             commands/list_devices.cc commands/render.cc
                             commands/render_request.cc commands/run_plan.cc
                             commands/stats.cc commands/version.cc
                             cpu_check.cc crash_report.cc device_listing.cc devices.cc
                             frames.cc movies.cc node_stage.cc
                             stack_trace.cc stats_report.cc tev.cc
                             thread_stacks.cc
                     DEPENDS core cluster coordinator delegate device device::cpu
                             device::gpu discovery movie remote render resume
                             ext::mdns ext::ocio
                             ext::oidn ext::oiio ext::openvdb ext::opensubdiv
                             ext::embree ext::usd ext::osl ext::json
                             ext::ffmpeg)
# The CPU check runs before anything else, on any CPU of the target
# (cpu_check.cc): the last -march wins over the one of every
# build.
set_source_files_properties(cpu_check.cc PROPERTIES
                            COMPILE_OPTIONS
                              "-march=${UMBRA_ARCH_BASELINE}"
                            COMPILE_DEFINITIONS "UMBRA_ARCH=\"${UMBRA_ARCH}\"")
target_include_directories(umbra PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(umbra PRIVATE absl::symbolize umbra_app_diagnostics
                                    umbra_app_stats)
set_target_properties(umbra PROPERTIES
                      RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
if(UMBRA_GPU_ENABLED)
  add_dependencies(umbra umbra_device_gpu_backend)
endif()
