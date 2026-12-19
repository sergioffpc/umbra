// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How an endpoint is written for people: its address in dotted decimal,
// then its port. An address is the loopback's when its first byte is 127.

#include "umbra/network/transport/transport.h"

#include <format>
#include <string>

namespace umbra::network::transport {

std::string FormatEndpoint(const Endpoint& endpoint) {
  return std::format("{}:{}", endpoint.address, endpoint.port);
}

bool IsLoopback(const Endpoint& endpoint) {
  return endpoint.address.octets.front() == kLoopback.octets.front();
}

}  // namespace umbra::network::transport
