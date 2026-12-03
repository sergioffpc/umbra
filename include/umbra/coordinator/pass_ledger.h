// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Where every pass of a product frame is, as the coordinator of a
// distributed render hands them out: the owner of held and returned
// passes.
//
// A pass leaves the product frame's counter (include/umbra/device/
// pass_counter.h) in a block, to one render node, which then holds it
// until a partial film that holds it has folded into the coordinator's
// film (include/umbra/coordinator/film_fold.h): only then is it beyond a
// render node's loss. A render node that is lost, or that leaves, renders
// nothing more, so every pass it holds returns: those of its blocks it had
// not rendered, those it rendered and sent in no film, and those of a film
// cut short, which the double-buffered fold discarded. A returned pass is
// handed out again before any new one, so that the passes of a render node
// lost are rendered while the others still render the product frame; it
// renders once, since it leaves the ledger again only once it is back.
//
//   counter ──block──► held by render node r ──film folds──► folded
//      ▲                     │
//      └──── returned ◄──────┘ r lost, or leaves
//
// A pass is in exactly one place at a time: not yet handed out, held by one
// render node, returned, or folded. So once nothing is left to hand out and
// no render node holds a pass, every pass is folded, and none can come
// back. A product frame resumed from a checkpoint starts with the passes
// of the checkpoint's film folded, and its counter hands out only the
// others.

#ifndef UMBRA_COORDINATOR_PASS_LEDGER_H_
#define UMBRA_COORDINATOR_PASS_LEDGER_H_

#include <cstdint>
#include <map>

#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/pass_ranges.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// The passes of one product frame, as above. A render node is named by its
// number in the run. Not thread-safe: the coordinator's thread that
// receives calls it.
class PassLedger {
 public:
  // The ledger of a product frame of `samples_per_pixel` passes, at least
  // 1, none handed out.
  explicit PassLedger(std::uint32_t samples_per_pixel)
      : counter_(samples_per_pixel) {}
  // The ledger of a product frame of `samples_per_pixel` passes, at least
  // 1, resumed from a checkpoint whose film holds the passes of `folded`:
  // it hands out only the others.
  PassLedger(std::uint32_t samples_per_pixel, const device::PassRanges& folded)
      : counter_(samples_per_pixel, folded, nullptr) {}

  // A block of at most `size` passes, at least 1, for `render_node`, which
  // then holds them: consecutive passes of the first range returned, if
  // any, else the next of the counter. Empty when neither has any.
  [[nodiscard]] device::PassBatch Take(std::uint32_t render_node,
                                       std::uint32_t size);

  // A film of `render_node` holding the passes of `ranges` has folded: it
  // holds them no more.
  void Folded(std::uint32_t render_node, const device::PassRanges& ranges);

  // `render_node` is lost, or leaves: every pass it holds returns, to be
  // handed out again first. Gives them.
  [[nodiscard]] device::PassRanges Return(std::uint32_t render_node);

  // The passes `render_node` holds.
  [[nodiscard]] device::PassRanges Held(std::uint32_t render_node) const;

  // Whether a pass is left to hand out: returned, or never handed out.
  [[nodiscard]] bool HasPassesLeft() const;

  // The passes left to hand out: returned, or never handed out.
  [[nodiscard]] std::uint64_t PassesLeft() const;

  // Whether any render node holds a pass, which may still come back.
  [[nodiscard]] bool IsHeld() const;

 private:
  // The passes never handed out.
  device::PassCounter counter_;
  // The passes returned and not handed out again.
  device::PassRanges returned_;
  // What each render node holds, by its number; none for one that holds
  // nothing.
  std::map<std::uint32_t, device::PassRanges> held_;
};

// The passes of `from` that are not in `taken`.
[[nodiscard]] device::PassRanges Without(const device::PassRanges& from,
                                         const device::PassRanges& taken);

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_COORDINATOR_PASS_LEDGER_H_
