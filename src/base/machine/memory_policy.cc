// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Sets the memory policy of a thread, and finds the node of a page, through
// the system calls get_mempolicy(2) and set_mempolicy(2). It calls them
// directly, not through the library libnuma. What a memory policy is, and why
// a device binds its threads to its node, is in
// include/umbra/base/machine/memory_policy.h.
//
// The kernel takes a set of nodes as a mask: an array of bits, one per node,
// where bit n is 1 when node n is in the set.
//
// 1. BindThreadMemory checks that the node fits the mask. It reads the
//    thread's policy. Then it sets MPOL_BIND with a mask of that one node's
//    bit.
// 2. RestoreThreadMemory sets the saved policy again. The default policy
//    gets no mask.
// 3. NodeOfPage asks get_mempolicy for the node of the page at an address
//    (MPOL_F_NODE | MPOL_F_ADDR). The kernel returns the node in place of
//    the mode.

#include "umbra/base/machine/memory_policy.h"

#include <linux/mempolicy.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"

namespace umbra::base::machine {
namespace {

// The bits of one word of a node mask. The kernel's masks are of unsigned
// longs, 64 bits on x86-64 and aarch64.
constexpr std::size_t kWordBits = sizeof(std::uint64_t) * CHAR_BIT;
// The bits of a node mask: the highest node it can name, plus one.
constexpr std::size_t kMaskBits =
    std::tuple_size_v<decltype(MemoryPolicy::nodes)> * kWordBits;

// Returns the error of a system call `call` that set errno.
core::Error KernelError(std::string_view call) {
  return {core::ErrorCode::kUnavailable,
          std::format("{}: {}", call, std::generic_category().message(errno))};
}

// Calls get_mempolicy(2), without libnuma. It reads the thread's policy into
// `mode` and `nodes`, a mask of kMaskBits. With MPOL_F_ADDR it reads the
// policy of the page at `address` instead. A null pointer skips its part.
std::expected<void, core::Error> GetMempolicy(
    int* UMBRA_NULLABLE mode, std::uint64_t* UMBRA_NULLABLE nodes,
    const void* UMBRA_NULLABLE address, unsigned int flags) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): syscall(2) is variadic.
  if (syscall(SYS_get_mempolicy, mode, nodes, kMaskBits, address, flags) != 0) {
    return std::unexpected(KernelError("get_mempolicy"));
  }
  return {};
}

// Calls set_mempolicy(2), without libnuma. It sets the calling thread's
// policy to `mode` over the nodes of `nodes`. `nodes` is a mask of
// kMaskBits, or null for MPOL_DEFAULT. The kernel reads one bit fewer than
// it is told, so the call passes kMaskBits + 1.
std::expected<void, core::Error> SetMempolicy(
    MemoryPolicyMode mode, const std::uint64_t* UMBRA_NULLABLE nodes) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): syscall(2) is variadic.
  if (syscall(SYS_set_mempolicy, std::to_underlying(mode), nodes,
              kMaskBits + 1) != 0) {
    return std::unexpected(KernelError("set_mempolicy"));
  }
  return {};
}

}  // namespace

std::expected<MemoryPolicy, core::Error> BindThreadMemory(
    identity::NumaNode node) {
  // The kernel's mask names a node by its bit.
  const std::int32_t number = std::to_underlying(node);
  if (number < 0 || std::cmp_greater_equal(number, kMaskBits)) {
    return std::unexpected(core::Error(core::ErrorCode::kInvalidArgument,
                                       std::format("no NUMA node {}", node)));
  }
  MemoryPolicy before;
  int mode = 0;
  if (auto got = GetMempolicy(&mode, before.nodes.data(), nullptr, 0);
      !got.has_value()) {
    return std::unexpected(got.error());
  }
  before.mode = MemoryPolicyMode{mode};
  MemoryPolicy bound{.mode = MemoryPolicyMode{MPOL_BIND}, .nodes = {}};
  const auto bit = static_cast<std::size_t>(number);
  bound.nodes.at(bit / kWordBits) = std::uint64_t{1} << (bit % kWordBits);
  return SetMempolicy(bound.mode, bound.nodes.data()).transform([&] {
    return before;
  });
}

void RestoreThreadMemory(const MemoryPolicy& policy) {
  // The policy was the thread's own, and the kernel took it before. So the
  // call cannot fail for the policy's sake.
  std::ignore =
      SetMempolicy(policy.mode, policy.mode == MemoryPolicyMode{MPOL_DEFAULT}
                                    ? nullptr
                                    : policy.nodes.data());
}

std::expected<identity::NumaNode, core::Error> NodeOfPage(const void* address) {
  // With MPOL_F_NODE, the kernel writes the node's number where it would
  // write the mode.
  int node = 0;
  return GetMempolicy(&node, nullptr, address, MPOL_F_NODE | MPOL_F_ADDR)
      .transform([&] { return identity::NumaNode{node}; });
}

}  // namespace umbra::base::machine
