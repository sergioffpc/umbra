# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Baseline warnings of every umbra target, all of them errors. The safety
# warnings (buffers, lifetimes, thread safety, nullability, conversions) live
# in UmbraSafety.cmake.
#
# -Wshadow makes a name that shadows another an error: a local that hides a
# parameter, an outer local, a field or a global reads as if it were the
# outer one, and the outer one, which the code after it uses, is never
# updated. The device code that nvcc compiles is held to the same rule in
# UmbraCuda.cmake.
#
# The settings apply through umbra_apply_warnings(<target>), called by the
# helpers in UmbraModules.cmake.

include_guard(GLOBAL)

function(umbra_apply_warnings target)
  # The nullability qualifiers of the safety header are a clang extension
  # that umbra adopts on purpose.
  target_compile_options(${target} PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow -Wno-nullability-extension)
  set_target_properties(${target} PROPERTIES COMPILE_WARNING_AS_ERROR ON)
endfunction()
