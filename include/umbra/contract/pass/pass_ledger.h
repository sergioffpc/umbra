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
// The solution. The coordinator node writes down where each pass of each zone
// of the image is (include/umbra/contract/film/zone_passes.h). A pass of a zone
// is in exactly one of four places:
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
//
// Zones. The ledger cuts a product into zones, given as it is made, and keeps
// the passes of each apart. A block holds passes of one zone. The ledger hands
// out the zones in their order: all the passes of the first zone, then those of
// the next. In a run on GPUs, the ledger has one zone, the whole image, and the
// passes go as the example above shows. In a run on CPU devices, the ledger
// also has one zone, the whole image, and TakeZone cuts a block from it: the
// next image tiles of the zone, as many as the render node renders in its
// share of the time, with every pass left of them.

#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/blocks.h"
#include "umbra/contract/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// The ledger of one product frame, as the file description says. A render node
// is named by its id in the run. The class is not thread-safe: only the
// coordinator node's receiving thread calls it.
class PassLedger {
 public:
  // The ledger of a product frame of `samples_per_pixel` passes in each zone of
  // `zones`, with none handed out. `samples_per_pixel` is at least 1. The zones
  // share no image tile. The checkpoint's film, when the product frame goes on
  // from one, holds the passes of `folded`, so the ledger hands out only the
  // others.
  PassLedger(base::quantity::SampleCount samples_per_pixel,
             std::span<const product::Zone> zones,
             const film::ZonePasses& folded = {});

  // Hands `render_node` a block of at most `size` passes of one zone, and
  // `size` is at least 1. The render node then holds them. The block comes from
  // the first range of returned passes, or from the first zone with passes
  // never handed out when none are returned. It is empty when neither has a
  // pass.
  [[nodiscard]] Block Take(base::identity::RenderNodeId render_node,
                           base::quantity::PassCount size);

  // Hands `render_node` a zone with every pass left of it in one range, as a
  // run on CPU devices hands out its work
  // (docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md). The
  // zone holds as many image tiles as `work` covers with those passes, and at
  // least one. It starts at the first image tile with returned passes, or
  // with passes never handed out when none are returned, and ends before an
  // image tile that holds other passes, or that lies in another zone of the
  // ledger. It is empty when no pass is left. For example, of image tiles of
  // 64 passes each, work of 200 passes of image tiles gives 3 image tiles.
  [[nodiscard]] Block TakeZone(base::identity::RenderNodeId render_node,
                               base::quantity::ImageTilePassTotal work);

  // Records that a partial film of `render_node` with the passes of `passes`
  // is folded. The render node no longer holds those passes.
  void Folded(base::identity::RenderNodeId render_node,
              const film::ZonePasses& passes);

  // Records that `render_node` is lost, or leaves. Every pass it holds
  // returns, and the ledger hands those passes out first. Returns them.
  [[nodiscard]] film::ZonePasses Return(
      base::identity::RenderNodeId render_node);

  // Records that a device of `render_node` lost the passes of `lost`: no
  // film of them will come. The passes of `lost` that the render node holds
  // return, as a lost render node's do. The render node keeps holding the
  // rest. Returns the passes that returned.
  [[nodiscard]] film::ZonePasses Return(
      base::identity::RenderNodeId render_node, const film::ZonePasses& lost);

  // Whether `render_node` holds every pass of `passes`, in its zone. A
  // partial film folds only when its render node holds each pass it names. A
  // film that names any other pass would fold a pass handed to another render
  // node, or one folded already.
  [[nodiscard]] bool IsHolding(base::identity::RenderNodeId render_node,
                               const film::ZonePasses& passes) const;

  // The passes that each image tile of the next zone holds (TakeZone): those
  // of the first range of returned passes, or of passes never handed out when
  // none are returned. None when no pass is left.
  [[nodiscard]] base::quantity::PassCount NextPasses() const;

  // The passes left to hand out, returned or never handed out, as passes of
  // image tiles.
  [[nodiscard]] base::quantity::ImageTilePassTotal PassesLeft() const;

 private:
  // Records that `render_node` holds the passes of `block`, if any.
  void Hold(base::identity::RenderNodeId render_node, const Block& block);

  // The zones the ledger was made with, sorted. A block never reaches past
  // one of them.
  std::vector<product::Zone> zones_;
  // The passes never handed out.
  film::ZonePasses left_;
  // The passes returned and not handed out again.
  film::ZonePasses returned_;
  // The passes each render node holds, by its id. A render node that holds
  // nothing has no entry.
  std::map<base::identity::RenderNodeId, film::ZonePasses> held_;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
