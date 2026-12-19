// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The comparisons of DNS names that discovery makes, declared in
// src/network/discovery/names.h.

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

std::string InstanceName(std::string_view cluster) {
  return std::format("{}.{}", cluster, kServiceType);
}

}  // namespace umbra::network::discovery::internal
