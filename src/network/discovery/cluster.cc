// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a cluster's name is checked, and how a coordinator node is described, in
// its TXT record and to people. include/umbra/network/discovery/cluster.h
// explains what a cluster is.

#include "umbra/network/discovery/cluster.h"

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
#include <utility>
#include <vector>

#include "names.h"
#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::discovery {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::network::discovery::internal::kMaxLabel;

// The ASCII DEL, a control character like those below the space.
constexpr char kDelete = '\x7f';

// Whether `byte` is an ASCII control character. RFC 6763 (section 4.1.1)
// keeps those out of instance names.
bool IsControl(char byte) {
  return static_cast<unsigned char>(byte) < static_cast<unsigned char>(' ') ||
         byte == kDelete;
}

// Room for the longest host name that POSIX allows, 255 bytes, and its NUL.
// Linux allows 64 bytes.
constexpr std::size_t kHostNameBytes = 256;

}  // namespace

std::expected<ClusterName, Error> ClusterName::FromText(std::string_view text) {
  if (text.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument, "the cluster's name is empty"));
  }
  if (text.size() > kMaxLabel) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("the cluster's name '{}' is {} bytes long; at most {}",
                    text, text.size(), kMaxLabel)));
  }
  if (text.contains('.')) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("the cluster's name '{}' has a dot", text)));
  }
  if (std::ranges::any_of(text, IsControl)) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 "the cluster's name has a control character"));
  }
  return ClusterName(text);
}

std::vector<base::bridge::mdns::TxtEntry> TxtOf(
    const base::core::Build& build) {
  return {
      {.key = std::string(kVersionKey), .value = build.version},
      {.key = std::string(kCommitKey), .value = build.commit},
  };
}

std::string Describe(const CoordinatorNode& coordinator_node) {
  return std::format("{} ({})", coordinator_node.host,
                     transport::FormatEndpoint(coordinator_node.endpoint));
}

std::expected<base::identity::HostName, Error> HostLabel() {
  // The buffer has one byte more than gethostname may fill. So the name
  // always ends in a NUL, even when the system cuts it.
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
  return base::identity::HostName(std::move(label));
}

}  // namespace umbra::network::discovery
