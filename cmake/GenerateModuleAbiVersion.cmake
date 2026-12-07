# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Script run at build time by umbra_add_module_abi_version
# (UmbraModuleAbi.cmake):
#
#   cmake -DINCLUDE_DIR=<dir> -DROOT=<header> -DTEMPLATE=<file.in>
#         -DOUTPUT=<file> -P GenerateModuleAbiVersion.cmake
#
# Collects ROOT, a path under INCLUDE_DIR, and every header under INCLUDE_DIR
# it includes as "umbra/...", directly or not; an include found nowhere under
# INCLUDE_DIR, a generated header such as the output itself, is left out.
# Hashes each header's path and contents, in the order of their paths, with
# SHA-256, and writes the first 32 bits of the hash as UMBRA_MODULE_ABI_VERSION
# into OUTPUT from TEMPLATE. configure_file() leaves OUTPUT untouched when its
# contents do not change.

cmake_minimum_required(VERSION 4.2)

set(headers "")
set(pending "${ROOT}")
while(pending)
  list(POP_FRONT pending header)
  if(header IN_LIST headers OR NOT EXISTS "${INCLUDE_DIR}/${header}")
    continue()
  endif()
  list(APPEND headers "${header}")
  file(STRINGS "${INCLUDE_DIR}/${header}" includes
       REGEX "^#include \"umbra/[^\"]+\"")
  foreach(line IN LISTS includes)
    string(REGEX REPLACE "^#include \"([^\"]+)\".*" "\\1" included "${line}")
    list(APPEND pending "${included}")
  endforeach()
endwhile()
list(SORT headers)

set(text "")
foreach(header IN LISTS headers)
  file(READ "${INCLUDE_DIR}/${header}" contents)
  string(APPEND text "${header}\n${contents}\n")
endforeach()
string(SHA256 hash "${text}")
string(SUBSTRING "${hash}" 0 8 version)
set(UMBRA_MODULE_ABI_VERSION "0x${version}U")

configure_file("${TEMPLATE}" "${OUTPUT}" @ONLY)
