// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The GPU module's one log hook, which every device and every part of the
// module shares.
//
// 1. Logging holds the hook in a function-local static, made on first use.
//    The loader sets it once, before any other call.

#include "support.h"

#include "umbra/base/diagnostic/log_hook.h"

namespace umbra::device::gpu::backend {

base::diagnostic::LogHook& Logging() {
  static base::diagnostic::LogHook hook;
  return hook;
}

}  // namespace umbra::device::gpu::backend
