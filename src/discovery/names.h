// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The comparisons of DNS names that both halves of discovery make: names
// compare without regard to the case of ASCII letters, and a host name's
// first label names the machine. Names are written as the bridge decodes
// them, with a dot after each label (include/umbra/ext/mdns/records.h).

#ifndef UMBRA_DISCOVERY_NAMES_H_
#define UMBRA_DISCOVERY_NAMES_H_

#include <cstddef>
#include <string>
#include <string_view>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::discovery::internal {

// The longest DNS label, in bytes (RFC 1035, section 2.3.4): an instance's
// label, the cluster's name, or a host's.
inline constexpr std::size_t kMaxLabel = 63;

// Whether `lhs` and `rhs` are the same DNS label or name: equal once ASCII
// letters are folded to lower case (RFC 1034, section 3.1); other bytes,
// those of UTF-8 included, must match exactly.
[[nodiscard]] bool EqualsIgnoringCase(std::string_view lhs,
                                      std::string_view rhs);

// The first label of `name`, "render-01" of `render-01.local.`, which names
// a machine to people; `name` whole when it has no dot.
[[nodiscard]] std::string FirstLabel(std::string_view name);

// `<cluster>._umbra._tcp.local.`, the instance name of a cluster.
[[nodiscard]] std::string InstanceName(std::string_view cluster);

}  // namespace umbra::discovery::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DISCOVERY_NAMES_H_
