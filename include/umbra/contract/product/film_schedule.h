// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the host, the code on the CPU that drives the devices, gets their films
// while they still render. This file owns the copy request and the film
// schedule.
//
// The problem. A device renders a product into a film in its own memory, the
// device film (include/umbra/contract/film/film_layout.h). A product may take
// hours. The coordinator node, the process that directs the render, needs what
// is done so far long before the end, to show the image and to save it. So each
// render node, a process that renders, sends it a partial film from time to
// time: the films of its devices, merged into one. For that, the devices have
// to give up their films in the middle of their work. A film cannot be read
// while the device writes to it, or some pixels would be newer than others. And
// a device that is stopped for it renders nothing meanwhile.
//
// The solution. Nobody stops a device. A device renders in batches of passes,
// each about 100 ms long (include/umbra/contract/pass/batch_size.h). Between
// two batches, its film is whole. So the host leaves a request, and each device
// looks for one after every batch:
//
//   cpu0   ▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒ ✓ H ▒▒▒▒▒▒▒▒▒▒▒▒▒▒
//   cpu1   ▒▒▒▒▒▒▒▒▒▒ ✓ ▒▒▒▒▒▒▒▒▒▒▒▒ ✓ H ▒▒▒▒▒▒▒
//                            ▲
//                            cpu0 raises the request
//
//   ▒  the device renders a batch
//   ✓  the device looks for a request
//   H  the device hands its film over
//
// - The copy request is what the host leaves, a counter. Each request adds 1 to
//   it. A device that finds a number other than the one it answered last gives
//   its film. One film answers every request raised before it.
// - The film schedule says when a partial film is due. The devices themselves
//   ask it, after each batch, before they look at the counter. So the device
//   that finds a film due raises the request, and is the first to answer it.
//   In the drawing, that is cpu0. cpu1 answers after the batch it is on.
//
// What a device gives. With a film schedule, a device hands its film over, and
// starts it again at zero passes. It also hands its film over, unasked, before
// it waits for passes and after its last batch. Without a film schedule, as in
// the tests and benchmarks of a device, it gives a copy and keeps its passes.
// include/umbra/contract/film/host_film.h owns both ways, and the merge.
//
// Where a device may wait. A device takes no lock while it renders a batch
// (docs/adr/0003-no-allocations-on-the-hot-path.md). Between two batches it may
// wait for:
//
// - the lock of its film on the host's side, its HostFilm. The host holds that
//   lock while it reads the film, or merges it;
// - passes, when its feed has none
//   (include/umbra/contract/pass/pass_feed.h);
// - on a render node, the lock over the node's feeds
//   (include/umbra/network/service/render_node.h). The device takes that lock
//   before and after each batch, to decide whether to ask for passes or for a
//   partial film. The threads that handle the frames, the messages received,
//   the films and the heartbeat take the lock too.
//
// That last lock must never be held for long, since every device needs it. So a
// thread that holds it waits for no film. To learn whether the devices have
// handed anything over, it reads each HostFilm's count of passes, which takes
// no lock. And no device ever waits for the network. What a device asks for
// goes in a queue, and another thread sends it. A partial film is sent only
// once its merge has let go of the HostFilms.
//
// A product's frame parameters carry both to the devices
// (include/umbra/contract/product/frame_parameters.h).

#pragma once

#include <atomic>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::product {

// Is the tag of the copy requests raised.
struct RaisedCopy {
  using Rep = std::uint64_t;
};

// How many copy requests were raised.
using CopyRequestCount = base::quantity::Count<RaisedCopy>;

// The copy request of one product: a counter that the host raises, and that
// each device reads after every batch. A device answers a request with its film
// (film::FilmHandOff in include/umbra/contract/film/film_hand_off.h). The
// file's description says how. Any thread may raise it while the devices read
// it.
class CopyRequest {
 public:
  // Asks every device for its film.
  void Raise() { generation_.fetch_add(1, std::memory_order_acq_rel); }

  // The requests raised so far: 1 after the first, 0 before any. A device
  // reads it once per batch. It answers when the number is not the one that it
  // answered last.
  [[nodiscard]] CopyRequestCount generation() const [[clang::nonblocking]] {
    return CopyRequestCount(generation_.load(std::memory_order_acquire));
  }

 private:
  // See generation().
  std::atomic<std::uint64_t> generation_{0};
};

// The film schedule of one product on a render node. Devices reach it through
// FrameParameters::partial_films. The threads that drive the devices call it
// between two batches, off the hot path:
// 1. After each batch, a device calls AfterBatch, before it reads the copy
//    request. The schedule raises the request when a partial film is due.
// 2. A device that hands its film over then calls AfterHandOver. From the first
//    hand-over on, there is a partial film to send.
class FilmSchedule {
 public:
  FilmSchedule() = default;
  FilmSchedule(const FilmSchedule&) = delete;
  FilmSchedule& operator=(const FilmSchedule&) = delete;
  FilmSchedule(FilmSchedule&&) = delete;
  FilmSchedule& operator=(FilmSchedule&&) = delete;
  virtual ~FilmSchedule() = default;

  // Raises the frame's copy request when a partial film is due. A device
  // calls it after it renders a batch into its film.
  virtual void AfterBatch() = 0;

  // Records a hand-over. A device calls it after it hands its film over
  // and restarts the film at zero passes.
  virtual void AfterHandOver() = 0;
};

}  // namespace umbra::contract::product

UMBRA_ASSUME_NONNULL_END
