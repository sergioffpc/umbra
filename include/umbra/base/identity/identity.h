// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The identities of what renders: a render node of a run, and the NUMA node
// or the GPU behind a device
// (docs/adr/0069-quantities-carry-their-unit.md, rule 3). This file owns
// them, and what an identity is. A prim's ids are in
// include/umbra/contract/prim/prim_id.h.
//
// An identity names one thing among its kind, and only compares. It has no
// arithmetic, where an index steps (include/umbra/base/quantity/index.h).
// Its order is that of its numbers, which sorts a map's keys. So it is an
// enum class with an explicit underlying type and no enumerator. Each kind has
// a type of its own: a NUMA node is not taken for a CUDA ordinal, nor a render
// node for a frame.
//
//   BindThreadMemory(NumaNode{1});      // NUMA node 1
//   BindThreadMemory(CudaOrdinal{1});   // does not compile
//   BindThreadMemory(1);                // does not compile
//
// A raw number becomes an identity only by naming its type, at a boundary:
// sysfs, the CUDA runtime, the wire. std::to_underlying reads the number
// back there. An identity is written as its number
// (docs/adr/0069-quantities-carry-their-unit.md, rule 11), and this file
// gives each its std::formatter. So the file is host-only: no device code
// names a render node, a NUMA node or a GPU.

#pragma once

#include <concepts>
#include <cstdint>
#include <format>
#include <type_traits>
#include <utility>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::identity {

// Is a render node of a run, by its number in the run. The coordinator node
// numbers the render nodes from 1 up, in the order their connections open
// (include/umbra/network/transport/transport.h). No render node has
// kNoRenderNode.
enum class RenderNodeId : std::uint32_t {};

// Is the id of no render node. A hello holds it to ask for an id, and a
// refusal answers with it (include/umbra/network/transport/message.h). A
// render node posts its own devices under it
// (include/umbra/base/machine/live_devices.h).
inline constexpr RenderNodeId kNoRenderNode{0};

// Is a NUMA node of the machine, by its number in sysfs
// (include/umbra/base/machine/cpu_topology.h). A CPU device renders on the
// cores of one NUMA node.
enum class NumaNode : std::int32_t {};

// Is a GPU of the machine, by its CUDA ordinal. The CUDA runtime numbers the
// GPUs it sees from 0 up (include/umbra/base/bridge/cuda/runtime.h). A GPU
// device renders on one GPU.
enum class CudaOrdinal : std::int32_t {};

// Is any of the identities above.
template <typename T>
concept Identity = std::same_as<T, RenderNodeId> || std::same_as<T, NumaNode> ||
                   std::same_as<T, CudaOrdinal>;

}  // namespace umbra::base::identity

// Writes an identity as its number, with the options of an integer.
template <umbra::base::identity::Identity Id>
struct std::formatter<Id, char>
    : std::formatter<std::underlying_type_t<Id>, char> {
  // Writes `identity` into the context's output.
  template <typename Context>
  Context::iterator format(Id identity, Context& context) const {
    return std::formatter<std::underlying_type_t<Id>, char>::format(
        std::to_underlying(identity), context);
  }
};

UMBRA_ASSUME_NONNULL_END
