// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The checks and descriptions of what a coordinator and its workers share,
// declared in include/umbra/discovery/cluster.h.

#include "umbra/discovery/cluster.h"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <string>
#include <string_view>

#include "names.h"
#include "umbra/core/error.h"
#include "umbra/ext/mdns/records.h"

namespace umbra::discovery {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;
using ::umbra::discovery::internal::kMaxLabel;

// The ASCII DEL, a control character like those below the space.
constexpr char kDelete = '\x7f';

// Whether `byte` is an ASCII control character, which RFC 6763 (section
// 4.1.1) keeps out of instance names.
bool IsControl(char byte) {
  return static_cast<unsigned char>(byte) < static_cast<unsigned char>(' ') ||
         byte == kDelete;
}

}  // namespace

std::expected<void, Error> CheckClusterName(std::string_view name) {
  if (name.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument, "the cluster's name is empty"));
  }
  if (name.size() > kMaxLabel) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("the cluster's name '{}' is {} bytes long; at most {}",
                    name, name.size(), kMaxLabel)));
  }
  if (name.contains('.')) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("the cluster's name '{}' has a dot", name)));
  }
  if (std::ranges::any_of(name, IsControl)) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 "the cluster's name has a control character"));
  }
  return {};
}

std::string Describe(const Coordinator& coordinator) {
  return std::format("{} ({}:{})", coordinator.host,
                     ext::mdns::ToString(coordinator.address),
                     coordinator.port);
}

}  // namespace umbra::discovery
