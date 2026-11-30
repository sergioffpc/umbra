// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How an endpoint is written for people: the address in dotted decimal,
// then the port.

#include "umbra/cluster/transport.h"

#include <format>
#include <string>

namespace umbra::cluster {

std::string FormatEndpoint(const Endpoint& endpoint) {
  const auto& bytes = endpoint.address;
  return std::format("{}.{}.{}.{}:{}", std::get<0>(bytes), std::get<1>(bytes),
                     std::get<2>(bytes), std::get<3>(bytes), endpoint.port);
}

}  // namespace umbra::cluster
