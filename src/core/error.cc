// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The constructor of Error.
//
// 1. Store the code, and move the message in: it is taken by value, so a
//    caller that builds it in place (std::format, a literal) never pays a
//    second copy.

#include "umbra/core/error.h"

#include <string>
#include <utility>

namespace umbra::core {

Error::Error(ErrorCode code, std::string message)
    : code_(code), message_(std::move(message)) {}

}  // namespace umbra::core
