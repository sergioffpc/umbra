// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A message formatted only when it is needed. A call that succeeds then
// formats nothing (docs/adr/0003-no-allocations-on-the-hot-path.md). The
// CUDA and OptiX bridges take the message of a call's error this way. The
// file is header-only, since those bridges are linked into the GPU module,
// which links no umbra module.

#pragma once

#include <format>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::core {

// A format string and its arguments, made into a message only when Format
// is called. A LazyFormat refers to the arguments, as std::format_args
// does. So it lives only as long as the expression that makes it. A
// function takes it as a parameter, as std::vformat takes its arguments.
// The function formats it, or not, before it returns.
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
