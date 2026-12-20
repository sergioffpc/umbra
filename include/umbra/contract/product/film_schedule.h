// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the host asks the devices for their films while they render a
// product: the copy request, and the film schedule that raises it on a
// render node. A product's frame parameters carry both to its devices
// (include/umbra/contract/product/frame_parameters.h).
// include/umbra/contract/film/host_film.h owns what a device hands over, and
// the merge of the films.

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

// The copy request: how the host asks the devices for their films while
// they render a product. On a render node, the FilmSchedule raises the
// request when a partial film falls due. Each device then hands its film
// over to the host after the batch it is rendering (film::FilmHandOff). A
// device without a FilmSchedule copies its film instead, and keeps its passes.
// One film answers every request raised before it.
//
// The host never stops the devices. A request costs each device one
// hand-over of its film, between two batches. A device that nothing asks
// hands its film over only before it waits for passes, and after its last
// batch.
//
// A device waits only between two batches, off the hot path
// (docs/adr/0003-no-allocations-on-the-hot-path.md). It waits for:
// - its HostFilm's lock, as it hands over or copies its film. The host holds
//   that lock while it reads the film, or takes it into a merge;
// - its feed, when no pass is at hand;
// - on a render node, the render node's lock over its feeds
//   (include/umbra/network/service/render_node.h). The device takes that lock
//   before and after each batch. It decides there whether to ask for passes or
//   for a partial film. The render node's other threads take the lock too: the
//   frames' thread, the receiving thread, the films' thread and the
//   heartbeat's thread.
//
// The thread that holds the render node's lock may count the passes every
// device has handed over, to decide whether a film is due. It reads each
// HostFilm's count of passes, which takes no lock. So it never waits for a
// hand-over or a merge, and the devices behind it on the render node's lock
// never wait for one either.
//
// A device never waits on a send. What a device asks for is queued, and
// another thread sends it. A partial film is sent only once its merge has
// released the HostFilms.
class CopyRequest {
 public:
  // Asks every device for its film.
  void Raise() { generation_.fetch_add(1, std::memory_order_acq_rel); }

  // The requests raised so far: 1 after the first, 0 before any. A device
  // reads it once per batch. The device answers the request when the
  // number has changed since the batch before.
  [[nodiscard]] CopyRequestCount generation() const [[clang::nonblocking]] {
    return CopyRequestCount(generation_.load(std::memory_order_acquire));
  }

 private:
  // See generation().
  std::atomic<std::uint64_t> generation_{0};
};

// The film schedule tells a render node's devices when a partial film of
// their product falls due (see above). Devices reach it through
// FrameParameters::partial_films.
// - After each batch, a device asks the schedule, before it reads the copy
//   request. The schedule raises the copy request when a film is due.
// - So the device that finds a film due hands its film over after that same
//   batch. The other devices hand theirs over after their current batch.
// - Each device tells the schedule once it has handed its film over. The
//   partial film can then be sent.
// The devices' threads call it between two batches, off the hot path.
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
