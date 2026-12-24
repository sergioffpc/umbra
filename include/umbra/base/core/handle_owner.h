// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The owner of a library's handle: an object that holds the handle, and gives
// it back to the library when the object goes away.
//
// The problem. Many libraries that umbra calls are written in C. Such a
// library makes something, such as a stream of work for a GPU, and hands back
// a handle: a pointer or a number that stands for it. Whoever holds the handle
// has to call another function of the library to release it, once and only
// once. A handle that is never released wastes memory until the program ends.
// One that is released twice corrupts the library's own records. By hand this
// goes wrong easily, because a function may return early, at any step that
// fails.
//
// The solution. A HandleOwner holds the handle, and its destructor calls the
// library's release function. C++ runs the destructor on every way out of a
// function, early returns included. An owner can be moved and not copied, so a
// handle never has two owners, and is never released twice.
//
// The file is header-only. The code for the GPU is a separate binary, the GPU
// module, which links no module of umbra. The bridges to CUDA and OptiX are
// part of that binary, and they own their handles with this class too.

#pragma once

#include <utility>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::core {

// Owns a `Handle`, and calls `Release` on it when destroyed or replaced.
// The handle is a pointer or an integer. Its value-initialized value, null
// or 0, means none.
//
// `Release` cannot fail, or logs its failure. An owner whose release can
// fail, and must say so, has a Destroy of its own.
template <typename Handle, auto Release>
class UMBRA_OWNER HandleOwner {
 public:
  HandleOwner() = default;
  // Takes ownership of `handle`, which may be none.
  explicit HandleOwner(Handle handle) : handle_(handle) {}
  HandleOwner(const HandleOwner&) = delete;
  HandleOwner& operator=(const HandleOwner&) = delete;
  // Takes `other`'s handle, and leaves `other` owning none.
  HandleOwner(HandleOwner&& other) noexcept
      : handle_(std::exchange(other.handle_, Handle{})) {}
  // Releases its own handle and takes `other`'s. `other` then owns none.
  HandleOwner& operator=(HandleOwner&& other) noexcept {
    if (this != &other) {
      reset(std::exchange(other.handle_, Handle{}));
    }
    return *this;
  }
  // Releases its handle, if any.
  ~HandleOwner() { reset(); }

  // Gives the handle, still owned. It gives none when it owns none.
  [[nodiscard]] Handle get() const { return handle_; }

  // Releases the handle it owns, if any, and owns `handle` instead. It
  // never calls Release on none.
  void reset(Handle handle = Handle{}) {
    if (const Handle released = std::exchange(handle_, handle);
        released != Handle{}) {
      Release(released);
    }
  }

  // Gives up the handle, unreleased, and owns none.
  [[nodiscard]] Handle release() { return std::exchange(handle_, Handle{}); }

 private:
  // The owned handle, or Handle{} for none.
  Handle handle_{};
};

}  // namespace umbra::base::core

UMBRA_ASSUME_NONNULL_END
