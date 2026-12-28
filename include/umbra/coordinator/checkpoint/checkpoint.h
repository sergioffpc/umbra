// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A run, the states it goes through, and its checkpoints: the files from which
// a stopped run goes on, one for each frame. This file owns what a run is, what
// its states are, and what a checkpoint holds and why that is enough.
//
// A run. A run is one `umbra render` over its frames, the images of an
// animation, which it renders one after another. A run may take hours or days,
// and the process that renders it may end before the run does. The next process
// then goes on with the same run. So a run spans every process that worked on
// it.
//
// The states. A run is in one of six states:
//
//                                ┌──▶ completed
//   pending ──────▶ running ─────┼──▶ suspended ──┐
//      ▲                         ├──▶ cancelled ──┤
//      │                         └──▶ failed ─────┤
//      └───────── the same command, again ────────┘
//
// - pending: umbra loads the scene. Nothing renders.
// - running: the frames render, from the first commit on. A commit gives the
//   devices a frame to render.
// - completed: every frame is finished: it is in its files, with all its
//   passes. No checkpoint is left.
// - suspended: the run stopped on request, and wrote a checkpoint first. A run
//   that went through its frames up to an earlier pass is suspended too: each
//   unfinished frame has its checkpoint (`umbra render --to-pass`,
//   include/umbra/coordinator/run/coordinator_node.h).
// - cancelled: the user gave up what rendered since the last checkpoint.
//   Nothing more is written, and every file stays as it was. The run goes on
//   from its last checkpoint, if it wrote one.
// - failed: an error, a crash or a kill ended the process. The run goes on from
//   its last checkpoint, if it wrote one.
//
// A pending run can also fail. A request to suspend or cancel it waits until
// the coordinator node, the process that directs the render, has read the
// scene.
//
// Stopping a run. The user, or the system that runs umbra, asks a run to stop
// with a signal. A signal is a short message from the operating system to a
// process. Three of them stop a run:
//
// - SIGTERM asks a program to end, as a machine does before it shuts down. The
//   run suspends.
// - SIGTSTP is Ctrl-Z in a terminal. The run suspends.
// - SIGINT is Ctrl-C in a terminal. The run cancels, but only once a second
//   Ctrl-C confirms it (include/umbra/coordinator/run/cancel_confirmation.h).
//
// The first request that is made decides. From then on, no other request
// changes how the run stops. So a run that is writing its checkpoint is not
// cancelled halfway.
//
// A signal interrupts a thread at any point, perhaps while it holds a lock. If
// the function that handles the signal asked for the same lock, it would wait
// forever. So a handler may do very little. Here it only changes an atomic
// variable of RunControl, and the coordinator node looks at that variable as it
// works.
//
// Why a checkpoint. A frame may take hours, and it is in no file until it is
// whole. If the process ended before that, all the work on the frame would be
// lost. So the coordinator node saves the frame in progress to a file, its
// checkpoint, every 15 minutes and as the run suspends
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md,
// docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md).
//
// What a checkpoint holds. A frame has one or more products, which are the
// image files that it writes (include/umbra/contract/product/render_product.h).
// For each product, the coordinator node keeps a product film
// (include/umbra/contract/film/product_film.h). The checkpoint copies three
// things from it:
//
// - the means: for each pixel and each quantity of the image, such as the
//   color, the mean of the samples rendered so far;
// - the counts: how many samples each pixel's means average;
// - the zone passes: how many sample passes those samples come from, in each
//   zone of the image (include/umbra/contract/film/zone_passes.h). A sample
//   pass is one sample of every pixel, and a zone is a run of image tiles
//   (include/umbra/contract/product/image_tiles.h). A pixel in no zone holds no
//   sample.
//
// Why that is enough. The passes are numbered, and a pass computes the same
// values whoever renders it, and whenever. The passes of a pixel are rendered
// in order, so the passes that an image tile holds are its first ones, and the
// count says what is left to do. For example, a product has 16 passes, and its
// checkpoint holds 8 in the image tiles 0 to 3, and 4 in the image tiles 4 to
// 7:
//
//   pass             0       4       8       12      16
//   image tiles 0–3  ████████████████                    in the checkpoint
//   image tiles 4–7  ████████                            in the checkpoint
//
// The resumed run renders the passes 8 to 15 of the image tiles 0 to 3, and 4
// to 15 of the image tiles 4 to 7. The counts then say how to join them with
// the means. Say that a pixel's mean is 0.5 over 8 samples, and that
// the 8 new samples have a mean of 0.7. Both halves weigh the same, so the
// pixel becomes 0.6. That is the mean of all 16 samples, as if the run had
// never stopped, up to the rounding of the additions.
//
// One frame. A checkpoint holds one frame, with each product of that frame. A
// product that is whole has all its passes, one that has not started has none,
// and its numbers are 0. Several frames of a run may be unfinished, and each
// then has a checkpoint of its own
// (docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md).
//
// Frames render one after another
// (docs/adr/0036-frames-render-one-after-another.md), and a frame is saved only
// once the frame before it has been written to its files. The coordinator node
// waits for that write to end, and a write ends only once the disk has the
// image. So every frame that the run went through is on the disk, in its images
// or in its checkpoint, before the checkpoint of the next one is.
//
// What a crash loses. A crash, or a power cut, gives no time to write anything.
// The run goes on from the last checkpoint that was written. That one is up to
// 15 minutes old, or a little more when the coordinator node had to wait for
// the disk or for the frame before. The passes that joined the frame after it
// are rendered again.
//
// A frame that finished before the crash is safe: it has its images, and no
// checkpoint. The checkpoint of a finished frame stays for a moment, until the
// next frame has one (src/coordinator/run/checkpoints.h). After a crash in that
// moment, the frame counts as unfinished. It goes on from that checkpoint, and
// its images are written again.
//
// A run that crashes before its first checkpoint has nothing to go on from.
//
// The files themselves are safe from a power cut. umbra waits until the disk
// has a checkpoint or an image, and only then gives it its name. So a power cut
// leaves each of them whole: the new one, or the one that it was to replace.
// The resumed run skips the frames that are finished, and their images are all
// there. Only on a file system that cannot flush a directory may
// the last ones be missing (include/umbra/base/bridge/oiio/oiio.h).
//
// Two other files own the rest. The layout of the file, and how a crash in the
// middle of a write leaves the last checkpoint whole, are in
// include/umbra/coordinator/checkpoint/checkpoint_file.h. How a run goes on
// from the file is in include/umbra/coordinator/checkpoint/resume.h. When the
// coordinator node writes one, and how it stops its render nodes, is in
// include/umbra/coordinator/run/coordinator_node.h.

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/projection.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/product/film_value.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::checkpoint {

// What a run is asked to do instead of rendering on.
enum class RunStop : std::uint8_t {
  // Nothing: the run renders on.
  kNone,
  // Stop with a checkpoint, to be resumed. SIGTERM and SIGTSTP ask it.
  kSuspend,
  // Stop at once. Nothing more of the frame in progress is written, and nothing
  // is deleted. SIGINT asks it, once a second SIGINT confirms it
  // (include/umbra/coordinator/run/cancel_confirmation.h).
  kCancel,
};

// The signals that stop a run, as RunControl::Signal takes them.
enum class StopSignal : std::uint8_t {
  // SIGINT, Ctrl-C. It asks to cancel, which a second SIGINT confirms.
  kInterrupt,
  // SIGTERM, or SIGTSTP, Ctrl-Z. It suspends the run.
  kSuspend,
};

// What RunControl::Signal did with a signal.
enum class SignalTaken : std::uint8_t {
  // The signal is an interrupt, and is counted. The coordinator node confirms
  // the cancel or lets it lapse.
  kCounted,
  // The run suspends from this signal on.
  kSuspending,
  // Nothing: the run stops already, as requested() says.
  kIgnored,
};

// Carries the request to stop from a signal handler to the coordinator node.
// The handler sets it, and the coordinator node reads it as it works. It keeps
// the first request, and ignores every later one.
//
// An interrupt (SIGINT) requests nothing by itself. RunControl only counts it,
// since a handler does not know how long ago the last one came. The coordinator
// node reads the count and its clock, and requests the cancel once a second
// interrupt confirms the first
// (include/umbra/coordinator/run/cancel_confirmation.h).
class RunControl {
 public:
  // Asks the run to stop as `stop` says, unless the run was asked already.
  // A signal handler may call it, since it is one lock-free atomic operation.
  void Request(RunStop stop) {
    RunStop none = RunStop::kNone;
    requested_.compare_exchange_strong(none, stop, std::memory_order_relaxed);
  }

  // Takes `signal`. While the run renders on, an interrupt is counted and a
  // suspend is requested. Once the run stops, suspending or cancelling, a
  // signal changes nothing. So a suspend never becomes a cancel. A signal
  // handler may call it, since it uses lock-free atomic operations only.
  SignalTaken Signal(StopSignal signal) {
    if (requested() != RunStop::kNone) {
      return SignalTaken::kIgnored;
    }
    if (signal == StopSignal::kInterrupt) {
      interrupts_.fetch_add(1, std::memory_order_relaxed);
      return SignalTaken::kCounted;
    }
    RunStop none = RunStop::kNone;
    return requested_.compare_exchange_strong(none, RunStop::kSuspend,
                                              std::memory_order_relaxed)
               ? SignalTaken::kSuspending
               : SignalTaken::kIgnored;
  }

  // What the run was asked: kNone until a request.
  [[nodiscard]] RunStop requested() const {
    return requested_.load(std::memory_order_relaxed);
  }

  // The interrupts counted so far, while the run rendered on. After the largest
  // number it holds, the count goes on from 0. So a reader subtracts the count
  // it saw last, and gets the new interrupts even then.
  [[nodiscard]] std::uint32_t interrupts() const {
    return interrupts_.load(std::memory_order_relaxed);
  }

 private:
  // A signal handler may touch only a lock-free atomic.
  static_assert(std::atomic<RunStop>::is_always_lock_free);
  static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
  // See requested().
  std::atomic<RunStop> requested_{RunStop::kNone};
  // See interrupts().
  std::atomic<std::uint32_t> interrupts_{0};
};

// One render var of a product in a checkpoint. A render var is one quantity
// of an image, such as its color or its depth
// (include/umbra/contract/product/render_vars.h). The checkpoint holds only
// the vars that the devices render, and not the denoised color, which is
// computed from them once the frame is whole.
struct CheckpointVar {
  // The var's name. The denoiser, which removes the noise of an image, may
  // need a quantity that the product has no var for. That quantity goes by
  // its own name ("albedo").
  std::string name;
  // The var's values per pixel, 1 to 4.
  base::quantity::ChannelCount channels{1};
  // What those values are: light as CIE XYZ, or the var's own channels
  // (include/umbra/contract/product/film_value.h). A resumed run goes on only
  // when its film holds the same.
  contract::product::FilmValue value = contract::product::FilmValue::kAsShown;
  // The running mean of the samples of the product's passes: `channels`
  // values per pixel of the data window. The pixels run row by row from its
  // top left. All are 0 for a product of no pass.
  std::vector<float> means;
};

// How a product's camera sees the frame. The product's image records it
// (include/umbra/coordinator/image/product_file.h), and the coordinator node
// learns it from a render node. The checkpoint keeps it, so that a resumed run
// can write the image of a frame that needs no render node any more.
struct CheckpointView {
  // From the scene's world space to the camera's space.
  base::math::Transformd<base::math::World, base::math::Camera> world_to_camera;
  // From world space to a position in the image, in NDC.
  base::math::Projectiond<base::math::World> world_to_ndc;
  // The width of a pixel over its height, as the image records it.
  double pixel_aspect_ratio = 1.0;
};

// One render product of a frame in progress, in a checkpoint.
struct CheckpointProduct {
  // The product's file, with the frame's number in its name:
  // "beauty.1001.exr". It is empty when the checkpoint does not name one. The
  // coordinator node names the file of every product, started or not.
  std::string file;
  // The product's resolution, width then height, and its data window, the
  // rectangle of pixels that is rendered: the window's top left pixel, then its
  // width and its height (include/umbra/contract/product/image.h).
  std::array<std::int32_t, 2> resolution{};
  std::array<std::int32_t, 2> data_origin{};
  std::array<std::int32_t, 2> data_size{};
  // The product's samples per pixel: the passes it renders in all.
  base::quantity::SampleCount samples_per_pixel;
  // The passes that the product's means average, in each zone of its image.
  contract::film::ZonePasses passes;
  // How its camera sees the frame. It means nothing for a product of no pass.
  CheckpointView view;
  // The count plane of the product film: how many samples each pixel's means
  // average (include/umbra/contract/film/film_layout.h). It holds one float
  // per pixel of the data window, row by row from the window's top left.
  // All are 0 for a product of no pass.
  std::vector<float> samples;
  // The vars that the devices render, in the order of the product's render
  // buffers.
  std::vector<CheckpointVar> vars;
};

// The fewest passes that a pixel of `product` holds: 0 when one holds none.
[[nodiscard]] base::quantity::PassCount LeastPassesOf(
    const CheckpointProduct& product);

// The size and modification time of a file that a render read besides the
// stage's layers, such as a texture, an image laid over a surface. When either
// differs, umbra takes the file as changed. So it need not read the file, which
// may be gigabytes.
struct FileStamp {
  // The file's absolute path.
  std::string path;
  // The file's size, and its modification time since 1970, in nanoseconds.
  // Both are 0 when the system cannot reach the file. That is so for a UDIM
  // set, a texture made of several files. Its path holds "<UDIM>" in place of
  // each file's number, and no file has that name.
  base::quantity::Bytes bytes{0};
  std::chrono::sys_time<std::chrono::nanoseconds> modified;
};

// A frame in progress of a run, as a checkpoint holds it.
struct CheckpointFrame {
  // The frame's time code, its place in the scene's animation. None is the
  // default time, for a scene rendered without animation.
  std::optional<base::quantity::TimeCode> time_code;
  // Each product of the render settings committed last, in their order.
  std::vector<CheckpointProduct> products;
  // The files that the devices hold besides the layers: the textures. The
  // coordinator node holds no device and reads no texture, so the checkpoints
  // that it writes list none
  // (include/umbra/coordinator/checkpoint/resume.h).
  std::vector<FileStamp> files;
};

}  // namespace umbra::coordinator::checkpoint

UMBRA_ASSUME_NONNULL_END
