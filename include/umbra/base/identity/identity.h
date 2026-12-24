// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The identities of what renders: a render node, and the NUMA node or the GPU
// that a device renders on (docs/adr/0069-quantities-carry-their-unit.md, rule
// 3). This file owns them, and what an identity is.
//
// What an identity is. An identity is a number that serves only as a name: it
// says which one. A machine with two GPUs calls them 0 and 1. The sum of the
// two numbers names no GPU, and GPU 1 is not twice GPU 0. All that such numbers
// are good for is to ask whether two of them are the same, and to sort a table.
// An index looks alike, but it is a position in a sequence, so it has a next
// one (include/umbra/base/quantity/index.h).
//
// The problem. Many things have such a number. A NUMA node is a group of CPU
// cores with memory of its own, and BindThreadMemory takes the number of one,
// to place a thread's memory there. As plain integers, the number of a GPU
// would compile in its place. The memory could then lie far from the cores that
// read it. The program would still run, only slower, so nobody would notice.
//
// The solution. Each kind of identity has a type of its own, and the compiler
// refuses one for another:
//
//   BindThreadMemory(NumaNode{1});      // NUMA node 1
//   BindThreadMemory(CudaOrdinal{1});   // does not compile
//   BindThreadMemory(1);                // does not compile
//
// The type is an enum class with an explicit underlying type and no enumerator.
// An enum class compares and has no arithmetic, which is what an identity
// needs. Its order is that of its numbers.
//
// Raw numbers. A raw number becomes an identity only where the code names the
// type, at a boundary: sysfs, where Linux describes the machine, the CUDA
// runtime, which drives the GPUs, and the messages between machines.
// std::to_underlying reads the number back there.
//
// An identity is written as its number
// (docs/adr/0069-quantities-carry-their-unit.md, rule 11), and this file gives
// each its std::formatter. So the file is host-only: no device code names a
// render node, a NUMA node or a GPU. The ids of a scene's prims are identities
// too, in include/umbra/contract/prim/prim_id.h.

#pragma once

#include <concepts>
#include <cstdint>
#include <format>
#include <type_traits>
#include <utility>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::identity {

// Is a render node of a run: one of the processes, on one machine or several,
// that render it together. The coordinator node, which hands out their work,
// numbers them from 1 up, in the order their connections open
// (include/umbra/network/transport/transport.h). No render node has
// kNoRenderNode.
enum class RenderNodeId : std::uint32_t {};

// Is the id of no render node. A hello holds it to ask for an id, and a
// refusal answers with it (include/umbra/network/transport/message.h). A
// render node posts its own devices under it
// (include/umbra/base/machine/live_devices.h).
inline constexpr RenderNodeId kNoRenderNode{0};

// Is a NUMA node of the machine: a group of CPU cores with memory of its own
// (include/umbra/base/machine/cpu_topology.h). The number is the one that Linux
// gives it in sysfs. A CPU device renders on the cores of one NUMA node.
enum class NumaNode : std::int32_t {};

// Is a GPU of the machine, by its CUDA ordinal: the number that the CUDA
// runtime gives it. The runtime numbers the GPUs it sees from 0 up
// (include/umbra/base/bridge/cuda/runtime.h). A GPU device renders on one GPU.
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
