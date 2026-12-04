// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How an endpoint and a build are written for people: the address in
// dotted decimal, then the port; the version, then the commit. An address
// is the loopback's when its first byte is 127.

#include "umbra/cluster/transport.h"

#include <format>
#include <string>

namespace umbra::cluster {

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

}  // namespace umbra::cluster
