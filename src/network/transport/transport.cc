// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How an endpoint is written for people, and how to tell the loopback. An
// endpoint is written as its address, a colon and its port. An address belongs
// to the loopback when its first number is 127.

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
