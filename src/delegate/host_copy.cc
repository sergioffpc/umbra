// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The one function of the host copies that is not plain data: the number
// of values of a primvar. The theory of host copies is in
// src/delegate/host_copy.h.
//
// 1. Count the numbers the primvar holds, floats or integers alike.
// 2. Divide by the components of a value, guarding a primvar of none.

#include "host_copy.h"

#include <cstddef>
#include <variant>

namespace umbra::delegate::internal::host {

std::size_t Primvar::Count() const {
  const std::size_t numbers =
      std::visit([](const auto& numbers) { return numbers.size(); }, values);
  // A primvar converted with no components holds no values, rather than
  // dividing by zero.
  return components == 0 ? 0 : numbers / components;
}

}  // namespace umbra::delegate::internal::host
