# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# The spectral tables, computed as umbra builds: a program of the build's own
# writes their bytes, which a generated source embeds. Solving for them takes
# seconds even when optimized, so the program always is, whatever the preset.
umbra_add_executable(umbra_make_spectral_tables
                     SOURCES make_spectral_tables.cc observer_table.cc
                             uplift_solver.cc
                     DEPENDS base::colorimetry base::core base::math
                             base::quantity render::backend::density)
umbra_see_headers(umbra_make_spectral_tables PRIVATE render/backend/spectrum)
target_compile_options(umbra_make_spectral_tables PRIVATE -O2)

set(tables "${CMAKE_CURRENT_BINARY_DIR}/spectral_tables.bin")
set(embedded_tables "${CMAKE_CURRENT_BINARY_DIR}/embedded_spectral_tables.cc")
add_custom_command(
  OUTPUT "${embedded_tables}"
  COMMAND umbra_make_spectral_tables "${tables}"
  COMMAND "${CMAKE_COMMAND}" "-DINPUT=${tables}" "-DOUTPUT=${embedded_tables}"
          -DFUNCTION=EmbeddedSpectralTables
          -DNAMESPACE=umbra::render::backend::spectrum
          -P "${UMBRA_EMBED_SCRIPT}"
  DEPENDS umbra_make_spectral_tables "${UMBRA_EMBED_SCRIPT}"
  BYPRODUCTS "${tables}"
  COMMENT "Computing the spectral tables"
  VERBATIM)

# The embedded bytes alone, position-independent, since the GPU module links
# them too.
add_library(umbra_spectral_tables STATIC "${embedded_tables}")
set_target_properties(umbra_spectral_tables PROPERTIES
                      POSITION_INDEPENDENT_CODE ON)
umbra_apply_settings(umbra_spectral_tables)

# Header-only but for the copy of the tables: the wavelengths of a path, the
# observer and the uplift.
umbra_add_module(
  render/backend/spectrum
  SOURCES
  blackbody.cc
  spectral_tables.cc
  DEPENDS
  base::colorimetry
  base::core
  base::math
  base::quantity
  render::backend::density
  LINK
  umbra_spectral_tables)
