// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Where every sample pass of each image tile of a product frame is, while the
// coordinator node hands the image tiles out. A product frame is one render
// product of one frame, and a pass is one sample of every pixel. This file owns
// the pass ledger.
//
// The problem. The coordinator node hands zones of image tiles to render nodes,
// which are other processes, often on other machines. A machine may lose its
// power or its network at any time. The passes it had are then rendered by
// nobody, and the image would lack them. If they are handed out again, no pass
// may count twice.
//
// The solution. The coordinator node writes down how many passes of each image
// tile are in each place (include/umbra/contract/film/zone_passes.h). A pass of
// an image tile is in exactly one of four places:
//
// 1. Not handed out: still in the counter.
// 2. Held by one render node. The coordinator node gave it the image tile in a
//    zone (include/umbra/contract/pass/zone_feed.h), and no film with the pass
//    has folded.
// 3. Returned: the render node that held it is lost, and no other has it yet.
// 4. Folded: a film that holds the pass has reached the coordinator node, which
//    added it to the product film (include/umbra/contract/film/product_film.h).
//    Only now is the pass safe.
//
//   counter ──zone──▶ held by a render node ──film folds──▶ folded
//                       ▲              │
//                     zone             │ render node lost, or leaves
//                       │              ▼
//                       └── returned ◀─┘
//
// A zone holds every pass left of its image tiles. For example, two image
// tiles, A and B, of 8 passes go to two render nodes, 1 and 2, and 1 is lost:
//
//   what happens                 counter   node 1   node 2   returned  folded
//   the start                    A 0–7
//                                B 0–7
//   image tile A for node 1      B 0–7     A 0–7
//   image tile B for node 2                A 0–7    B 0–7
//   a film of A's 0–1 folds                A 2–7    B 0–7              A 0–1
//   render node 1 is lost                           B 0–7    A 2–7     A 0–1
//   image tile A for node 2                         A 2–7              A 0–1
//                                                   B 0–7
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
// only the passes that the GPU lost return. They are the last passes of each of
// its image tiles that the render node holds: a film of the first ones may
// still be on its way. The returned passes of an image tile wait until no
// render node holds a pass of it, so that the passes of each pixel still go in
// order.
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
// the passes of each apart. A zone handed out lies in one of them. A run has
// one, the whole image, on CPU devices and on GPUs alike, and TakeZone cuts a
// zone from it: the next image tiles, with every pass left of them, as many as
// the work that the coordinator node sizes for the render node covers
// (src/coordinator/run/frame_passes.h).

#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/zone_feed.h"
#include "umbra/contract/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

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
             std::span<const contract::product::Zone> zones,
             const contract::film::ZonePasses& folded = {});

  // Hands `render_node` a zone with every pass left of its image tiles
  // (docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md): the
  // last ones of each, after those that the image holds. The zone holds as
  // many image tiles as `work` covers with those passes, and at least one. It
  // starts at the first image tile with returned passes that no render node
  // holds a pass of, or with passes never handed out when there is none, and
  // ends before an image tile that holds another count, or that lies in
  // another zone of the ledger. It is empty when no pass is left to hand out
  // now. For example, of image tiles of 64 passes each, work of 200 passes of
  // image tiles gives 3 image tiles.
  [[nodiscard]] contract::pass::TakenZone TakeZone(
      base::identity::RenderNodeId render_node,
      base::quantity::ImageTilePassTotal work);

  // Records that a partial film of `render_node` with the passes of `passes`
  // is folded. The render node no longer holds those passes.
  void Folded(base::identity::RenderNodeId render_node,
              const contract::film::ZonePasses& passes);

  // Records that `render_node` is lost, or leaves. Every pass it holds
  // returns, and the ledger hands those passes out first. Returns them.
  [[nodiscard]] contract::film::ZonePasses Return(
      base::identity::RenderNodeId render_node);

  // Records that a device of `render_node` lost the passes of `lost`, the
  // last ones of each image tile that the render node holds: no film of them
  // will come. Those that the render node holds return, as a lost render
  // node's do. The render node keeps holding the rest. Returns the passes
  // that returned.
  [[nodiscard]] contract::film::ZonePasses Return(
      base::identity::RenderNodeId render_node,
      const contract::film::ZonePasses& lost);

  // Whether `render_node` holds at least as many passes as `passes` names, in
  // each image tile. A partial film folds only when its render node holds the
  // passes it names. A film that names more would fold passes handed to
  // another render node, or folded already.
  [[nodiscard]] bool IsHolding(base::identity::RenderNodeId render_node,
                               const contract::film::ZonePasses& passes) const;

  // The passes that each image tile of the next zone holds (TakeZone): those
  // of the first zone of returned passes that no render node holds a pass of,
  // or of passes never handed out when there is none. None when no pass is
  // left to hand out now.
  [[nodiscard]] base::quantity::PassCount NextPasses() const;

  // The passes left to hand out, returned or never handed out, as passes of
  // image tiles.
  [[nodiscard]] base::quantity::ImageTilePassTotal PassesLeft() const;

 private:
  // The passes that the render nodes hold, added up.
  [[nodiscard]] contract::film::ZonePasses Held() const;
  // The returned passes of the image tiles that no render node holds a pass
  // of: those that TakeZone may hand out.
  [[nodiscard]] contract::film::ZonePasses Free() const;

  // The passes of each image tile.
  base::quantity::PassCount samples_per_pixel_;
  // The zones the ledger was made with, sorted. A zone handed out never
  // reaches past one of them.
  std::vector<contract::product::Zone> zones_;
  // The passes never handed out.
  contract::film::ZonePasses left_;
  // The passes returned and not handed out again.
  contract::film::ZonePasses returned_;
  // The passes each render node holds, by its id. A render node that holds
  // nothing has no entry.
  std::map<base::identity::RenderNodeId, contract::film::ZonePasses> held_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
