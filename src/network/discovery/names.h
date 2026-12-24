// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The operations on DNS names that both halves of discovery need. A DNS name is
// a row of labels with a dot after each, such as `render-01.local.`
// (include/umbra/base/bridge/mdns/records.h). DNS holds two names equal when
// they differ only in the case of ASCII letters, so `==` on their text would
// tell equal names apart. Discovery also reads a machine's name from the first
// label of its host's, and makes the name of a cluster's instance.

#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::discovery::internal {

// The longest DNS label, in bytes (RFC 1035, section 2.3.4). The limit holds
// for an instance's label, the cluster's name, and a host's label.
inline constexpr std::size_t kMaxLabel = 63;

// Whether `lhs` and `rhs` are the same DNS label or name. They are when they
// are equal once ASCII letters fold to lower case (RFC 1034, section 3.1).
// Other bytes, those of UTF-8 included, must match exactly.
[[nodiscard]] bool EqualsIgnoringCase(std::string_view lhs,
                                      std::string_view rhs);

// The first label of `name`, such as "render-01" of `render-01.local.`. It
// names a machine to people. It is `name` whole when `name` has no dot.
[[nodiscard]] std::string FirstLabel(std::string_view name);

// The instance name of the cluster whose name's text is `label`:
// `<label>._umbra._tcp.local.`.
[[nodiscard]] std::string InstanceName(std::string_view label);

}  // namespace umbra::network::discovery::internal

UMBRA_ASSUME_NONNULL_END
