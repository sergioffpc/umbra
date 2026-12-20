// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The pass ledger records where every sample pass of a product frame is,
// while the coordinator node hands the passes out. This file owns the held and
// returned passes.
//
// A pass leaves the product frame's counter in a block of passes, to one
// render node (include/umbra/contract/pass/pass_counter.h). The render node
// holds the pass until a partial film holding it folds into the product film
// (include/umbra/contract/film/product_film.h). Only then is the pass safe
// from the loss of the render node.
//
// A render node that is lost, or that leaves, renders nothing more. So every
// pass it holds returns to the ledger:
//
// - the passes of its blocks that it has not rendered;
// - the passes it rendered and sent in no partial film;
// - the passes of a partial film cut short, which the double-buffered fold
//   discards.
//
// A GPU of a render node may fail as it renders, while the render node
// renders on
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md). The
// passes lost with that device's film return the same way, and the render node
// keeps holding its others.
//
// The coordinator node hands out a returned pass before any new one. The other
// render nodes then render the lost passes while they render the product
// frame. A returned pass renders once, because it leaves the ledger again
// only after it is back.
//
//   counter ──block──► held by render node r ──film folds──► folded
//      ▲                     │
//      └──── returned ◄──────┘ r lost, or leaves
//
// A pass is in exactly one place at a time:
//
// 1. not yet handed out;
// 2. held by one render node;
// 3. returned;
// 4. folded.
//
// So when nothing is left to hand out and no render node holds a pass,
// every pass is folded. No pass can come back after that.
//
// A product frame resumed from a checkpoint starts with the passes of the
// checkpoint's film folded. Its counter hands out only the others.

#pragma once

#include <cstdint>
#include <map>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/pass/pass_counter.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// The passes of one product frame, as the file description says. A render
// node is named by its id in the run. The class is not thread-safe.
// Only the coordinator node's receiving thread calls it.
class PassLedger {
 public:
  // The ledger of a product frame of `samples_per_pixel` passes, with none
  // handed out. `samples_per_pixel` is at least 1.
  explicit PassLedger(base::quantity::SampleCount samples_per_pixel)
      : counter_(samples_per_pixel) {}
  // The ledger of a product frame of `samples_per_pixel` passes, at least 1,
  // resumed from a checkpoint. The checkpoint's film holds the passes of
  // `folded`, so the ledger hands out only the others.
  PassLedger(base::quantity::SampleCount samples_per_pixel,
             const film::PassRanges& folded)
      : counter_(samples_per_pixel, folded, nullptr) {}

  // Hands `render_node` a block of at most `size` passes, and `size` is at
  // least 1. The render node then holds the block. The block is consecutive
  // passes of the first returned range, if any, or else the counter's next.
  // The block is empty when neither has a pass.
  [[nodiscard]] film::PassBatch Take(base::identity::RenderNodeId render_node,
                                     base::quantity::PassCount size);

  // Records that a partial film of `render_node` with the passes of `ranges`
  // is folded. The render node no longer holds those passes.
  void Folded(base::identity::RenderNodeId render_node,
              const film::PassRanges& ranges);

  // Records that `render_node` is lost, or leaves. Every pass it holds
  // returns, and the ledger hands those passes out first. Returns them.
  [[nodiscard]] film::PassRanges Return(
      base::identity::RenderNodeId render_node);

  // Records that a device of `render_node` lost the passes of `lost`: no
  // film of them will come. The passes of `lost` that the render node holds
  // return, as a lost render node's do. The render node keeps holding the
  // rest. Returns the passes that returned.
  [[nodiscard]] film::PassRanges Return(
      base::identity::RenderNodeId render_node, const film::PassRanges& lost);

  // Whether `render_node` holds every pass of `ranges`. A partial film
  // folds only when its render node holds each pass it names. A film that
  // names any other pass would fold a pass handed to another render node,
  // or one folded already.
  [[nodiscard]] bool IsHolding(base::identity::RenderNodeId render_node,
                               const film::PassRanges& ranges) const;

  // The passes left to hand out: returned, or never handed out.
  [[nodiscard]] base::quantity::PassCount PassesLeft() const;

 private:
  // The passes never handed out.
  PassCounter counter_;
  // The passes returned and not handed out again.
  film::PassRanges returned_;
  // The passes each render node holds, by its id. A render node that holds
  // nothing has no entry.
  std::map<base::identity::RenderNodeId, film::PassRanges> held_;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
