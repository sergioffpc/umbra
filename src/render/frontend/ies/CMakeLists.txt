# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(pxr CONFIG REQUIRED)

# OpenUSD's IES parser, pxrIES (Cycles' LM-63 parser and USD's photometric
# layer), which OpenUSD builds only into hdEmbree and does not install: umbra
# builds its sources from those the dependency prefix keeps in src/OpenUSD/.
# Its headers are reached through a link under the build tree, at the path
# they include each other by, so that OpenUSD's other sources stay hidden.
find_path(UMBRA_PXR_IES_DIR pxrIES.cpp
          PATH_SUFFIXES src/OpenUSD/pxr/imaging/plugin/hdEmbree/pxrIES
          NO_DEFAULT_PATH PATHS ${CMAKE_PREFIX_PATH} ENV CMAKE_PREFIX_PATH
          REQUIRED)
set(umbra_pxr_ies_root "${CMAKE_CURRENT_BINARY_DIR}/pxr-ies")
set(umbra_pxr_ies_link
    "${umbra_pxr_ies_root}/pxr/imaging/plugin/hdEmbree/pxrIES")
cmake_path(GET umbra_pxr_ies_link PARENT_PATH umbra_pxr_ies_parent)
file(MAKE_DIRECTORY "${umbra_pxr_ies_parent}")
file(CREATE_LINK "${UMBRA_PXR_IES_DIR}" "${umbra_pxr_ies_link}" SYMBOLIC)
set(umbra_pxr_ies_sources "${UMBRA_PXR_IES_DIR}/ies.cpp"
                          "${UMBRA_PXR_IES_DIR}/pxrIES.cpp")


# The photometry parser catches what pxrIES throws, so the module is built
# with exceptions and RTTI. pxrIES's two sources are compiled into it.
umbra_add_module(
  render/frontend/ies
  EXCEPTIONS
  SOURCES
  ies_photometry.cc
  ies_tilt.cc
  ${umbra_pxr_ies_sources}
  DEPENDS
  base::core
  base::math
  base::quantity
  LINK
  gf)

target_include_directories(umbra_render_frontend_ies SYSTEM PRIVATE
                           "${umbra_pxr_ies_root}")
# pxrIES is OpenUSD's code, not umbra's: it is compiled without umbra's
# warnings, which are errors. ies.cpp calls strtod and strtol without
# including <cstdlib>, which libc++ does not include for it.
set_source_files_properties(${umbra_pxr_ies_sources} PROPERTIES
                            COMPILE_OPTIONS "-w;-include;cstdlib")
