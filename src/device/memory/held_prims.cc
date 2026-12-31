// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The words of the messages with which the CPU and GPU devices fail a commit
// when an id does not fit. See include/umbra/device/memory/held_prims.h for how
// a device names a prim.
//
// A message is one sentence in three parts:
//
//   prototype    7     is updated twice
//   the kind     id    the rule that the id breaks
//
// Each kind has one word, in the singular. Each rule, an IdFault of
// include/umbra/device/memory/id_table.h, has one phrase, which ends the
// sentence.

#include "umbra/device/memory/held_prims.h"

#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include "umbra/device/memory/id_table.h"

namespace umbra::device::memory {
namespace {

// Why an id does not apply: the end of a sentence that starts with the
// kind and the id.
std::string_view ReasonOf(IdFault fault) {
  switch (fault) {
    case IdFault::kOutOfRange:
      return "is not below the number of ids of its kind";
    case IdFault::kRemovedNotHeld:
      return "is removed, but not held";
    case IdFault::kUpdatedNotHeld:
      return "is updated, but not held";
    case IdFault::kUpdatedTwice:
      return "is updated twice";
    case IdFault::kAddedHeld:
      return "is added, but already held";
    case IdFault::kHeldOutOfRange:
      return "is held, but not below the number of ids of its kind";
  }
  return "does not apply";
}

// The name of `kind` in messages, singular: "prototype".
std::string_view NameOf(PrimKind kind) {
  switch (kind) {
    case PrimKind::kPrototype:
      return "prototype";
    case PrimKind::kLight:
      return "light";
    case PrimKind::kCamera:
      return "camera";
    case PrimKind::kMaterial:
      return "material";
    case PrimKind::kTexture:
      return "texture";
  }
  return "prim";
}

}  // namespace

std::string MessageOf(const IdError& error, PrimKind kind) {
  return std::format("{} {} {}", NameOf(kind), error.id, ReasonOf(error.fault));
}

std::string NotHeldMessage(PrimKind kind, std::uint32_t key) {
  return std::format("{} {} is not held", NameOf(kind), key);
}

}  // namespace umbra::device::memory
