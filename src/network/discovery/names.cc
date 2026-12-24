// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How discovery compares DNS names and takes them apart.
// src/network/discovery/names.h says which names.

#include "names.h"

#include <algorithm>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>

#include "umbra/network/discovery/cluster.h"

namespace umbra::network::discovery::internal {
namespace {

// Folds `byte` to lower case when it is an ASCII capital. Any other byte
// stays as it is, so the bytes of a UTF-8 sequence never change.
char FoldAscii(char byte) {
  return byte >= 'A' && byte <= 'Z' ? static_cast<char>(byte - 'A' + 'a')
                                    : byte;
}

}  // namespace

bool EqualsIgnoringCase(std::string_view lhs, std::string_view rhs) {
  return std::ranges::equal(lhs, rhs, [](char left, char right) {
    return FoldAscii(left) == FoldAscii(right);
  });
}

std::string FirstLabel(std::string_view name) {
  return std::string(name.substr(0, name.find('.')));
}

std::string InstanceName(std::string_view label) {
  return std::format("{}.{}", label, kServiceType);
}

}  // namespace umbra::network::discovery::internal
