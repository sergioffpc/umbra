// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A phase's counters, its time and its reports to the sink. What a phase
// reports, and when, is in include/umbra/base/diagnostic/progress.h.
//
// 1. The constructor reads the clock and the installed sink. The phase
//    keeps that sink to its end. The constructor reports that the phase
//    began, unless the phase reports nothing or begins at ShowLine.
// 2. Add, SetTotal and Remove touch only the relaxed counters. The sink
//    reads them at its own pace.
// 3. Finish reads the clock first, so the time excludes the sink's work.
//    Then it reports the time. Fail reports the failure, and Stop the
//    reason the phase stopped. Each one ends the phase, once.

#include "umbra/base/diagnostic/progress.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string_view>

#include "umbra/base/core/safety.h"

namespace umbra::base::diagnostic {
namespace {

// The sink that phases report to. Null when no sink is installed.
std::atomic<ProgressSink*>& InstalledSink() {
  static std::atomic<ProgressSink*> sink{nullptr};
  return sink;
}

}  // namespace

void SetProgressSink(ProgressSink* UMBRA_NULLABLE sink) {
  InstalledSink().store(sink, std::memory_order_release);
}

void SetProgressNotice(std::string_view notice) {
  if (ProgressSink* const sink =
          InstalledSink().load(std::memory_order_acquire);
      sink != nullptr) {
    sink->Noticed(notice);
  }
}

ProgressPhase::ProgressPhase(std::string_view name, std::string_view unit,
                             ProgressRate rate)
    : ProgressPhase(name, unit, kUnknownTotal, rate) {}

ProgressPhase::ProgressPhase(std::string_view name, std::string_view unit,
                             std::uint64_t total, ProgressRate rate,
                             ProgressLine line)
    : name_(name),
      unit_(unit),
      rate_(rate),
      sink_(line == ProgressLine::kNone
                ? nullptr
                : InstalledSink().load(std::memory_order_acquire)),
      line_(line),
      start_(std::chrono::steady_clock::now()),
      total_(total) {
  if (sink_ != nullptr && line_ == ProgressLine::kWritten) {
    reported_ = Reported::kBegan;
    sink_->Began(*this);
  }
}

void ProgressPhase::ShowLine() {
  if (sink_ == nullptr || line_ != ProgressLine::kLater ||
      state_ == State::kEnded || reported_ == Reported::kBegan) {
    return;
  }
  reported_ = Reported::kBegan;
  sink_->Began(*this);
}

ProgressPhase::~ProgressPhase() {
  if (state_ == State::kRunning) {
    Fail();
  }
}

std::uint64_t ProgressPhase::Work() const {
  const std::uint64_t total = Total();
  return total == kUnknownTotal ? Done() : total;
}

std::chrono::duration<double> ProgressPhase::Finish(
    std::initializer_list<PhaseSize> sizes) {
  return FinishAt(std::chrono::steady_clock::now(), sizes);
}

std::chrono::duration<double> ProgressPhase::FinishAt(
    std::chrono::steady_clock::time_point end,
    std::initializer_list<PhaseSize> sizes) {
  if (state_ == State::kEnded) {
    return elapsed_;
  }
  elapsed_ = end - start_;
  state_ = State::kEnded;
  if (sink_ != nullptr) {
    sink_->Finished(*this, elapsed_, std::span<const PhaseSize>(sizes));
  }
  return elapsed_;
}

void ProgressPhase::Fail() {
  if (state_ == State::kEnded) {
    return;
  }
  state_ = State::kEnded;
  if (sink_ != nullptr) {
    sink_->Failed(*this);
  }
}

void ProgressPhase::Stop(PhaseStop why) {
  if (state_ == State::kEnded) {
    return;
  }
  state_ = State::kEnded;
  if (sink_ != nullptr) {
    sink_->Stopped(*this, why);
  }
}

}  // namespace umbra::base::diagnostic
