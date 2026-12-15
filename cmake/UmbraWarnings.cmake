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
# Five more that -Wall -Wextra leave off in clang, each a mistake that
# compiles silently:
#   - -Wimplicit-fallthrough: a case that runs into the next one without
#     [[fallthrough]], usually a forgotten break or return;
#   - -Wcomma: the comma operator, where a call's or an initializer's comma
#     was meant, or a `;` mistyped;
#   - -Wextra-semi: a stray `;`, after a function body or a namespace, that
#     hides a misplaced brace;
#   - -Wformat=2: a format string that is not a literal, or a printf-style
#     call whose arguments the compiler cannot check;
#   - -Wmissing-prototypes: a function with external linkage that no header
#     declares, which belongs in an anonymous namespace or is dead.
#
# The settings apply through umbra_apply_warnings(<target>), called by the
# helpers in UmbraModules.cmake.

include_guard(GLOBAL)

function(umbra_apply_warnings target)
  # The nullability qualifiers of the safety header are a clang extension
  # that umbra adopts on purpose.
  target_compile_options(${target} PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow -Wimplicit-fallthrough -Wcomma
    -Wextra-semi -Wformat=2 -Wmissing-prototypes -Wno-nullability-extension)
  set_target_properties(${target} PROPERTIES COMPILE_WARNING_AS_ERROR ON)
endfunction()
