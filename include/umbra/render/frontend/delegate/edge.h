// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The edge of the render delegate: the place where the exceptions of OpenUSD
// stop.
//
// The problem. OpenUSD, and the standard library under it, may throw
// exceptions. Most of umbra is built without them, and returns its errors
// instead (include/umbra/base/core/error.h). An exception that reached code
// built without exceptions would end the whole process on the spot, by
// std::terminate. A render of many hours would stop, and the caller could not
// report why.
//
// The solution. The render delegate derives from Hydra's classes, so it is
// built with exceptions, as the bridges are
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md). Every public
// function that reaches OpenUSD runs its body through AtEdge. AtEdge catches
// what the body throws, and returns it as a base::core::Error. The caller then
// reports it once, like any other error
// (docs/adr/0032-a-bridge-is-not-a-gateway.md, rule 2).
//
// A public function that does without AtEdge cannot throw:
//
// - an accessor, which returns a reference to what the session holds;
// - a function that reaches OpenUSD only through another public function, which
//   catches.
//
// The session's destructor also does without it, since a destructor has no way
// to return an error. It destroys OpenUSD's objects. Their destructors are
// noexcept, as every C++ destructor is unless it is declared otherwise. A throw
// there would end the process before anything could catch it.
//
// The error names the library. A function that renders a frame runs Hydra, and
// names "Hydra". A function that only reads the stage names "OpenUSD".

#pragma once

#include <exception>
#include <expected>
#include <format>
#include <string_view>
#include <type_traits>
#include <utility>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

// Runs `body`, which returns a std::expected of base::core::Error, and returns
// its result. An exception that `body` throws comes back as an error of
// kInternal instead. Its message is "<library>: <what>", where `library`
// names what threw ("OpenUSD", "Hydra"). An exception that is not a
// std::exception gives "<library>: an unknown exception".
template <typename Body>
  requires std::is_invocable_v<Body>
std::invoke_result_t<Body> AtEdge(std::string_view library, Body&& body) {
  try {
    return std::forward<Body>(body)();
  } catch (const std::exception& error) {
    return std::unexpected(
        base::core::Error(base::core::ErrorCode::kInternal,
                          std::format("{}: {}", library, error.what())));
  } catch (...) {
    return std::unexpected(
        base::core::Error(base::core::ErrorCode::kInternal,
                          std::format("{}: an unknown exception", library)));
  }
}

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
