// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A message that is put together only if somebody needs it.
//
// The problem. umbra checks the result of each call to the GPU's libraries. If
// the call failed, the error needs a message, such as "cannot use device 3".
// Putting that text together allocates memory and takes time. But almost every
// call succeeds, and its message would be thrown away. Code that renders
// pixels must not allocate at all
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// The solution. A LazyFormat holds what the message is made of: the format
// string, and references to its arguments. The caller makes one before it
// knows how the call ends, which costs next to nothing. If the call failed,
// Format puts the text together. If it succeeded, nobody calls Format, and
// nothing is allocated.
//
// The file is header-only. The bridges to CUDA and OptiX use it, and they are
// linked into the GPU module, which links no module of umbra.

#pragma once

#include <format>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::core {

// A format string and its arguments, made into a message only when Format
// is called. A LazyFormat copies neither: it refers to the caller's values,
// as std::format_args does. So it is valid only within the expression that
// makes it. Pass it to a function as an argument, and let the function format
// it, or not, before it returns. Never store one.
class LazyFormat {
 public:
  // Refers to `format` and `args` without copying them. Both must outlive
  // the LazyFormat.
  LazyFormat(std::string_view format, std::format_args args)
      : format_(format), args_(args) {}

  // The message: the format string with its arguments. Format allocates,
  // so a caller calls it only on failure, off the hot path.
  [[nodiscard]] std::string Format() const {
    return std::vformat(format_, args_);
  }

 private:
  // The std::format string, not owned.
  std::string_view format_;
  // The arguments, by reference to the caller's values.
  std::format_args args_;
};

}  // namespace umbra::base::core

UMBRA_ASSUME_NONNULL_END
