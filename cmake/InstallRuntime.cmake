# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Installs what umbra needs at run time besides its own binaries (run by the
# install rules of UmbraInstall.cmake, which set its inputs):
#
#   EXECUTABLE    umbra in the build tree
#   GPU_MODULE    the GPU module in the build tree, or empty
#   USD_LIB_DIR   OpenUSD's lib/, which holds usd/, and whose ../plugin/usd/
#                 holds its other plugins
#   OIDN_LIB_DIR  Open Image Denoise's lib/, which holds its devices (its
#                 lib/cmake/<package>/../..)
#   LICENSE_DIRS  directories with a <component>/ of license texts each,
#                 searched in order
#   SOURCE_DIR    umbra's sources, for its own license
#
# It installs OpenUSD's plugins, Open Image Denoise's devices, the libraries
# that umbra, the GPU module, the plugins and the devices need and the system
# does not provide, the license texts of umbra and of every component
# installed, and the corresponding source of the components whose license
# asks for it. A library that the table of components below does not cover,
# or a component without license texts, stops the install.

foreach(variable IN ITEMS EXECUTABLE GPU_MODULE USD_LIB_DIR OIDN_LIB_DIR
                          LICENSE_DIRS SOURCE_DIR)
  if(NOT DEFINED ${variable})
    message(FATAL_ERROR "InstallRuntime.cmake needs ${variable}")
  endif()
endforeach()

set(lib_dir "${CMAKE_INSTALL_PREFIX}/lib")
set(usd_plugin_dir "${USD_LIB_DIR}/../plugin/usd")
cmake_path(NORMAL_PATH usd_plugin_dir)

# The value of `key` in a line of a plugInfo.json: "LibraryPath": "<value>".
function(plug_info_value line key out)
  string(REGEX REPLACE ".*\"${key}\": *\"([^\"]*)\".*" "\\1" value "${line}")
  set(${out} "${value}" PARENT_SCOPE)
endfunction()

# OpenUSD's plugins. It loads each with dlopen, from the LibraryPath of its
# plugInfo.json, relative to the plugin's Root, which is relative to that
# file. Every plugInfo.json here holds a single plugin. The plugInfo.json at
# the top of each directory includes */resources/plugInfo.json, the plugins'
# own, which these patterns follow.
file(INSTALL "${USD_LIB_DIR}/usd" DESTINATION "${lib_dir}")
file(INSTALL "${usd_plugin_dir}" DESTINATION "${CMAKE_INSTALL_PREFIX}/plugin")
file(GLOB plug_infos "${USD_LIB_DIR}/usd/*/resources/plugInfo.json"
     "${usd_plugin_dir}/*/resources/plugInfo.json")
set(plugins)
foreach(plug_info IN LISTS plug_infos)
  cmake_path(GET plug_info PARENT_PATH plug_info_dir)
  set(plugin_root "${plug_info_dir}")
  file(STRINGS "${plug_info}" root_lines REGEX "\"Root\"")
  if(root_lines)
    list(GET root_lines 0 line)
    plug_info_value("${line}" Root relative_root)
    cmake_path(ABSOLUTE_PATH relative_root BASE_DIRECTORY "${plug_info_dir}"
               OUTPUT_VARIABLE plugin_root)
  endif()
  file(STRINGS "${plug_info}" library_lines REGEX "\"LibraryPath\"")
  foreach(line IN LISTS library_lines)
    plug_info_value("${line}" LibraryPath path)
    cmake_path(ABSOLUTE_PATH path BASE_DIRECTORY "${plugin_root}" NORMALIZE)
    if(NOT EXISTS "${path}")
      message(FATAL_ERROR "OpenUSD has no plugin library ${path}")
    endif()
    list(APPEND plugins "${path}")
  endforeach()
endforeach()
list(REMOVE_DUPLICATES plugins)

# Open Image Denoise's devices, which its core loads with dlopen from its own
# directory. Its CUDA device needs the CUDA driver, which the host provides.
cmake_path(NORMAL_PATH OIDN_LIB_DIR)
file(GLOB oidn_devices "${OIDN_LIB_DIR}/libOpenImageDenoise_device_*.so*")
if(NOT oidn_devices)
  message(FATAL_ERROR "Open Image Denoise has no device in ${OIDN_LIB_DIR}")
endif()

# The libraries of umbra, of the GPU module, of the plugins and of OIDN's
# devices, except those of the system, which the image takes from the
# distribution, and the CUDA driver.
file(GET_RUNTIME_DEPENDENCIES
     EXECUTABLES "${EXECUTABLE}"
     MODULES ${GPU_MODULE} ${plugins} ${oidn_devices}
     RESOLVED_DEPENDENCIES_VAR libraries
     UNRESOLVED_DEPENDENCIES_VAR unresolved
     PRE_EXCLUDE_REGEXES "^libcuda\\.so"
     POST_EXCLUDE_REGEXES "^/lib/" "^/lib64/" "^/usr/lib/")
if(unresolved)
  message(FATAL_ERROR "cannot find these libraries of umbra: ${unresolved}")
endif()
list(APPEND libraries ${oidn_devices})
# OpenUSD's own libraries are plugins too, loaded only with dlopen; the
# plugins in plugin/usd/ came with their directory.
foreach(plugin IN LISTS plugins)
  cmake_path(GET plugin PARENT_PATH plugin_dir)
  if(plugin_dir STREQUAL USD_LIB_DIR)
    list(APPEND libraries "${plugin}")
  endif()
endforeach()
list(REMOVE_DUPLICATES libraries)
foreach(library IN LISTS libraries)
  file(INSTALL "${library}" DESTINATION "${lib_dir}" FOLLOW_SYMLINK_CHAIN)
endforeach()

# The components of the libraries, by a pattern of the file name, each with
# the header-only components compiled into it: OpenImageIO and OSL contain
# robin-map.
set(component_patterns)
function(component pattern)
  list(LENGTH component_patterns index)
  list(APPEND component_patterns "${pattern}")
  set(component_patterns "${component_patterns}" PARENT_SCOPE)
  set(components_${index} ${ARGN} PARENT_SCOPE)
endfunction()
component("^lib(c\\+\\+|c\\+\\+abi|unwind|LLVM)\\." llvm-project)
component("^libtbb" oneTBB)
component("^libembree" embree)
component("^libImath" Imath)
component("^lib(Iex|IlmThread|OpenEXR)" openexr)
component("^libMaterialX" MaterialX)
component("^libOpenColorIO" OpenColorIO)
component("^libOpenImageDenoise" oidn)
component("^libopenpgl" openpgl)
component("^libOpenImageIO" OpenImageIO robin-map)
component("^libosl" OpenShadingLanguage robin-map)
component("^libosd" OpenSubdiv)
component("^libopenvdb" openvdb)
component("^libfmt" fmt)
component("^libpugixml" pugixml)
component("^libPtex" ptex)
component("^libpystring" pystring)
component("^libyaml-cpp" yaml-cpp)
component("^libtiff" libtiff)
component("^libusd_" OpenUSD)
component("^libav(codec|format|util)\\." FFmpeg)
component("^libaom\\." libaom)
component("^libabsl_" abseil-cpp)
component("^libAlembic\\." alembic)
component("^libsodium\\." libsodium)

# nlohmann/json and mjansson/mdns are components without a library:
# header-only, they are compiled into umbra itself. So is the OptiX Toolkit
# into the GPU module, whose root is optix-toolkit/.
set(components OpenUSD json mdns)
if(GPU_MODULE)
  list(APPEND components optix-toolkit)
endif()
foreach(library IN LISTS libraries)
  cmake_path(GET library FILENAME name)
  set(found)
  set(index 0)
  foreach(pattern IN LISTS component_patterns)
    if(name MATCHES "${pattern}")
      set(found ${components_${index}})
      break()
    endif()
    math(EXPR index "${index} + 1")
  endforeach()
  if(NOT found)
    message(FATAL_ERROR
            "${name} belongs to no known component; add it to the table of "
            "components in cmake/InstallRuntime.cmake")
  endif()
  list(APPEND components ${found})
endforeach()
list(REMOVE_DUPLICATES components)

# The license texts, the lists of the third-party code each component
# contains, which some keep next to them, and the patent licenses that come
# with some (libaom's, of the Alliance for Open Media).
set(licenses_dir "${CMAKE_INSTALL_PREFIX}/share/licenses")
file(INSTALL "${SOURCE_DIR}/LICENSE" "${SOURCE_DIR}/NOTICE"
     DESTINATION "${licenses_dir}/umbra")
foreach(component IN LISTS components)
  set(texts)
  foreach(directory IN LISTS LICENSE_DIRS)
    set(base "${directory}/${component}")
    file(GLOB texts LIST_DIRECTORIES false "${base}/LICENSE*"
         "${base}/NOTICE*" "${base}/COPYING*" "${base}/THIRD-PARTY*"
         "${base}/third-party-programs*" "${base}/PATENTS*")
    if(texts)
      break()
    endif()
  endforeach()
  if(NOT texts)
    message(FATAL_ERROR
            "no license text of ${component} in any of ${LICENSE_DIRS}")
  endif()
  file(INSTALL ${texts} DESTINATION "${licenses_dir}/${component}")
endforeach()

# The corresponding source of FFmpeg, whose LGPL asks that it come with the
# libraries (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md): one
# archive, share/source/FFmpeg.tar.gz, of the source the libraries were built
# from, as the dependency prefix keeps it in src/FFmpeg/, patched, and of the
# script that configured it, src/config/FFmpeg.cmake, which holds every
# option of the build. Gzip, which every system reads. gzip -n compresses it,
# with no time in its header, so that two installs write the same bytes
# (python3 -m forge audit --repeatable); CMake's own gzip writes the time.
set(source_dir "${CMAKE_INSTALL_PREFIX}/share/source")
find_program(UMBRA_GZIP gzip REQUIRED)
foreach(component IN ITEMS FFmpeg)
  if(NOT component IN_LIST components)
    continue()
  endif()
  set(sources)
  foreach(directory IN LISTS LICENSE_DIRS)
    if(IS_DIRECTORY "${directory}/${component}"
       AND EXISTS "${directory}/config/${component}.cmake")
      set(sources "${directory}")
      break()
    endif()
  endforeach()
  if(NOT sources)
    message(FATAL_ERROR
            "no source of ${component} with its config/${component}.cmake "
            "in any of ${LICENSE_DIRS}")
  endif()
  set(archive "${source_dir}/${component}.tar.gz")
  message(STATUS "Installing: ${archive}")
  file(MAKE_DIRECTORY "${source_dir}")
  set(tar "${source_dir}/${component}.tar")
  execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf "${tar}"
                          "${component}" "config/${component}.cmake"
                  WORKING_DIRECTORY "${sources}"
                  COMMAND_ERROR_IS_FATAL ANY)
  execute_process(COMMAND "${UMBRA_GZIP}" -n -f "${tar}"
                  COMMAND_ERROR_IS_FATAL ANY)
endforeach()
