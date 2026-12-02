// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The diagnostic device: a device that renders nothing, and checks each
// change set it receives instead. The render adds it beside the real
// devices when the device component logs at debug level, so that a change
// set the render delegate gets wrong fails the commit with a message that
// names the first inconsistency, instead of a device rendering the wrong
// prim. Change sets and how their ids apply are explained in
// include/umbra/device/change_set.h and include/umbra/device/id_table.h.
//
// Its digest of what it holds identifies the prims by their paths and
// texture files, never by their ids, which the render delegate assigns and
// reuses in an order of its own: two renders of one stage, or one stage
// committed whole and the same stage reached by updates, hold the same
// prims with the same values exactly when their digests are equal (up to
// the collisions of a 64-bit hash).

#ifndef UMBRA_DEVICE_DIAGNOSTIC_DEVICE_H_
#define UMBRA_DEVICE_DIAGNOSTIC_DEVICE_H_

#include <cstdint>
#include <expected>
#include <memory>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_counter.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// A device that keeps, of each prim it holds, its path, the sizes its
// updates are checked against, its references to other prims, and a digest
// of each of its parts. At each commit it applies the change set to that
// state and checks it: every id below its kind's count, added only when it
// does not hold it, updated or removed only when it does; every reference to
// a prim of another kind resolving to one it holds once the commit's
// additions are applied and its removals are not; the sizes of every array
// (motion samples as long as each other, indices in range, primvars as many
// as their rate asks), those of an updated prototype against the parts it
// keeps; an updated prototype giving only the members its flags name; and
// every numeric array aligned to kBufferAlignment. It logs what it received
// at debug level, as the device component, each prim updated or removed
// with it, and then the state it holds, with a digest of it that does not
// depend on the ids: two devices hold the same prims, with the same values,
// when their digests are equal.
class DiagnosticDevice final : public Device {
 public:
  // A device that holds no prim, before its first commit.
  DiagnosticDevice();
  DiagnosticDevice(const DiagnosticDevice&) = delete;
  DiagnosticDevice& operator=(const DiagnosticDevice&) = delete;
  DiagnosticDevice(DiagnosticDevice&&) = delete;
  DiagnosticDevice& operator=(DiagnosticDevice&&) = delete;
  ~DiagnosticDevice() override;

  // "diagnostic": not a name DeviceName makes, since it runs on no
  // hardware of its own.
  [[nodiscard]] std::string_view name() const override;

  // False: it checks the commits and renders nothing, and only a debug
  // log has it, so a frame's figures leave it out.
  [[nodiscard]] bool IsRenderer() const override;

  // False: it takes no pass, so it has no film to copy, and a checkpoint
  // waits for no copy of it.
  [[nodiscard]] bool CanCopyOnRequest() const override;

  // Fails with kInternal, naming the first inconsistency, and then holds
  // what it held before.
  [[nodiscard]] std::expected<void, core::Error> Commit(
      const ChangeSet& changes) override;

  // Renders nothing, and takes no pass: returns at once, leaving `film`
  // with none and `batches` empty.
  [[nodiscard]] std::expected<void, core::Error> Render(
      const FrameParameters& frame, PassCounter& passes, HostFilm& film,
      BatchLog& batches) override;

  // What it keeps of the prims it holds: a table per kind, by id, of their
  // paths, sizes, references and digests, never their values. Public, and
  // defined in the source, so that its helpers there can name it.
  struct State;

 private:
  // What it held after the last commit that was consistent; a commit
  // replaces it only once the whole change set has checked.
  std::unique_ptr<State> state_;
  // The commits it received, consistent or not; its log numbers each
  // commit by it, from 1.
  std::uint64_t commits_ = 0;
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_DIAGNOSTIC_DEVICE_H_
