// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How an endpoint and a build are written for people. An endpoint is its
// address in dotted decimal, then its port. A build is its version, then
// its commit. An address is the loopback's when its first byte is 127.

#include "umbra/network/transport/transport.h"

#include <format>
#include <string>

namespace umbra::network::transport {

std::string FormatEndpoint(const Endpoint& endpoint) {
  const auto& bytes = endpoint.address;
  return std::format("{}.{}.{}.{}:{}", std::get<0>(bytes), std::get<1>(bytes),
                     std::get<2>(bytes), std::get<3>(bytes), endpoint.port);
}

bool IsLoopback(const Endpoint& endpoint) {
  return std::get<0>(endpoint.address) == std::get<0>(kLoopback);
}

std::string FormatBuild(const Build& build) {
  return std::format("umbra {} built from {}", build.version, build.commit);
}

}  // namespace umbra::network::transport
