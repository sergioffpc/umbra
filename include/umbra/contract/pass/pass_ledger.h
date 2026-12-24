// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Where every sample pass of a product frame is, while the coordinator node
// hands the passes out. A product frame is one render product of one frame, and
// a pass is one sample of every pixel
// (include/umbra/contract/pass/pass_counter.h). This file owns the pass ledger.
//
// The problem. The coordinator node hands the passes to render nodes, which are
// other processes, often on other machines. A machine may lose its power or its
// network at any time. The passes it had are then rendered by nobody, and the
// image would lack them. If they are handed out again, no pass may count twice.
//
// The solution. The coordinator node writes down where each pass is. A pass is
// in exactly one of four places:
//
// 1. Not handed out: still in the counter.
// 2. Held by one render node. The coordinator node gave it the pass in a block
//    (include/umbra/contract/pass/blocks.h), and no film with it has folded.
// 3. Returned: the render node that held it is lost, and no other has it yet.
// 4. Folded: a film that holds the pass has reached the coordinator node, which
//    added it to the product film (include/umbra/contract/film/product_film.h).
//    Only now is the pass safe.
//
//   counter ──block──▶ held by a render node ──film folds──▶ folded
//                        ▲              │
//                      block            │ render node lost, or leaves
//                        │              ▼
//                        └── returned ◀─┘
//
// For example, a product of 8 passes goes to two render nodes, 1 and 2, and 1
// is lost:
//
//   what happens                counter   node 1   node 2   returned   folded
//   the start                   0–7
//   a block of 4 for node 1     4–7       0–3
//   a block of 4 for node 2               0–3      4–7
//   a film with pass 0 folds              1–3      4–7                 0
//   render node 1 is lost                          4–7      1–3        0
//   the next block, for node 2                     1–7                 0
//
// What returns. A lost render node renders nothing more, and so does one that
// leaves. So all that it holds returns:
//
// - the passes that it has not rendered;
// - the passes that it rendered, and sent in no film;
// - the passes of a film that was cut short on its way. The coordinator node
//   drops such a film whole.
//
// A GPU of a render node may fail while the rest of that render node goes on
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md). Then
// only the passes that the GPU lost return.
//
// Returned passes go out before new ones, so the other render nodes render them
// while they are still at work on the product.
//
// The end. When nothing is left to hand out, and no render node holds a pass,
// all passes are folded. None can return after that.
//
// A product frame that goes on from a checkpoint starts with the passes of the
// checkpoint's film folded.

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

// The ledger of one product frame, as the file description says. A render node
// is named by its id in the run. The class is not thread-safe: only the
// coordinator node's receiving thread calls it.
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
  // least 1. The render node then holds them. The block comes from the first
  // range of returned passes, or from the counter when none are returned. It is
  // empty when neither has a pass.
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
