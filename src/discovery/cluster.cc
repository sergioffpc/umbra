// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The checks and descriptions of what a coordinator and its render nodes share,
// declared in include/umbra/discovery/cluster.h.

#include "umbra/discovery/cluster.h"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "names.h"
#include "umbra/core/build_info.h"
#include "umbra/core/error.h"
#include "umbra/core/version.h"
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

// Room for the longest host name POSIX allows, 255 bytes, and its NUL;
// Linux allows 64.
constexpr std::size_t kHostNameBytes = 256;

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

std::vector<ext::mdns::TxtEntry> TxtOfThisBuild() {
  return {
      {
          .key = std::string(kVersionKey),
          .value = std::string(core::Version()),
      },
      {
          .key = std::string(kCommitKey),
          .value = std::string(core::GetBuildInfo().commit),
      },
  };
}

std::string Describe(const Coordinator& coordinator) {
  return std::format("{} ({}:{})", coordinator.host,
                     ext::mdns::ToString(coordinator.address),
                     coordinator.port);
}

std::expected<std::string, Error> HostLabel() {
  // One byte more than gethostname may fill, so that the name always ends
  // in a NUL, even when the system cut it.
  std::array<char, kHostNameBytes + 1> name{};
  if (gethostname(name.data(), name.size() - 1) != 0) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot read the host name: {}",
                          std::system_category().message(errno))));
  }
  std::string label = internal::FirstLabel(std::string_view(name.data()));
  if (label.empty() || label.size() > kMaxLabel) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("the host name '{}' does not start with a DNS label of "
                    "1 to {} bytes",
                    std::string_view(name.data()), kMaxLabel)));
  }
  return label;
}

}  // namespace umbra::discovery
