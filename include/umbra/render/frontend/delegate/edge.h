// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The edge of the render delegate is where the exceptions of OpenUSD, and of
// the standard library under it, stop. The render delegate derives from
// Hydra's classes, so it is built with exceptions, as the bridges are. The
// modules that call it are built without exceptions. The render node's
// service and the umbra program are among them. An exception that reached
// one of them would end the process in std::terminate. The caller could not
// report it once as an error
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md,
// docs/adr/0032-a-bridge-is-not-a-gateway.md, rule 2).
//
// So every public function of the render delegate that reaches OpenUSD runs
// its body through AtEdge. AtEdge turns what the body throws into a
// base::core::Error. A public function that skips AtEdge cannot throw:
//
// - an accessor that gives a reference to what the session holds;
// - a function that reaches OpenUSD only through another public function,
//   which catches.
//
// The session's destructor is the one exception to the rule. It cannot
// return an error. It destroys OpenUSD's objects, whose destructors are
// noexcept, as every C++ destructor is unless declared otherwise. A throw
// there would end in std::terminate wherever it were caught.
//
// The error names the library a function drives. The frame's functions run
// the render index and its task, and name "Hydra". The functions that only
// read the stage name "OpenUSD".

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
