# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# umbra goes to bin/ of the build tree, so that it finds the GPU module in
# lib/ as it does when installed.

# Abseil's symbolizer, which names the frames of the crash report and the
# thread stacks (stack_trace.h); umbra links nothing else of Abseil.
find_package(absl CONFIG REQUIRED)

umbra_add_executable(umbra
                     SOURCES main.cc bash_completion.cc channels.cc
                             checkpoint_thread.cc
                             command_line.cc
                             commands/command.cc commands/completion.cc
                             commands/encode.cc
                             commands/help.cc commands/list_devices.cc
                             commands/render.cc commands/version.cc
                             commands/worker.cc
                             cpu_check.cc crash_report.cc device_listing.cc devices.cc
                             frames.cc movies.cc product_file.cc
                             stack_trace.cc stats_report.cc tev.cc
                             thread_stacks.cc
                     DEPENDS core cluster delegate device device::cpu device::gpu
                             discovery movie remote render resume ext::mdns ext::ocio
                             ext::oidn ext::oiio ext::openvdb ext::opensubdiv
                             ext::embree ext::usd ext::osl ext::json
                             ext::ffmpeg)
# The CPU check runs before anything else, on any CPU of the target
# (cpu_check.cc): the last ${UMBRA_ARCH_FLAG} wins over the one of every
# build.
set_source_files_properties(cpu_check.cc PROPERTIES
                            COMPILE_OPTIONS
                              "${UMBRA_ARCH_FLAG}=${UMBRA_ARCH_BASELINE}"
                            COMPILE_DEFINITIONS "UMBRA_ARCH=\"${UMBRA_ARCH}\"")
target_include_directories(umbra PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(umbra PRIVATE absl::symbolize)
set_target_properties(umbra PROPERTIES
                      RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
if(UMBRA_GPU_ENABLED)
  add_dependencies(umbra umbra_device_gpu_backend)
endif()
