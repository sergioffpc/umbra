// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The constructor of Error.
//
// 1. Store the code, and move the message in. The constructor takes the
//    message by value. A caller that builds it in place, with std::format
//    or a literal, never pays a second copy.

#include "umbra/base/core/error.h"

#include <string>
#include <utility>

namespace umbra::base::core {

Error::Error(ErrorCode code, std::string message)
    : code_(code), message_(std::move(message)) {}

}  // namespace umbra::base::core
