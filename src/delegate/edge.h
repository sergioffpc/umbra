// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render delegate's edge: where the exceptions of OpenUSD, and of the
// standard library under it, stop. The delegate derives from Hydra's
// classes, so it is built with exceptions, as the bridges are; the modules
// that call it, the render node's service and the umbra program among
// them, are built without, and an exception that reached one would end the
// process in std::terminate instead of in an error its caller reports once
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md,
// docs/adr/0032-a-bridge-is-not-a-gateway.md, rule 2).
//
// So every public function of the delegate that reaches OpenUSD runs its
// body through AtEdge, which turns what it throws into a core::Error. A
// public function that does not is one that cannot throw: an accessor that
// gives a reference to what the session holds, or one that reaches OpenUSD
// only through another public function, which catches. The session's
// destructor is the one exception: it cannot return an error, and it
// destroys OpenUSD's objects, whose destructors are noexcept, as every C++
// destructor is unless declared otherwise, so that a throw there would end
// in std::terminate wherever it were caught.
//
// The error names the library a function drives: "Hydra" for the frame's
// functions, which run the render index and its task, and "OpenUSD" for
// those that only read the stage.

#ifndef UMBRA_DELEGATE_EDGE_H_
#define UMBRA_DELEGATE_EDGE_H_

#include <exception>
#include <expected>
#include <format>
#include <string_view>
#include <type_traits>
#include <utility>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// Runs `body`, which gives a std::expected of core::Error, and gives what it
// gives; an exception it throws comes back instead as an error of kInternal,
// "<library>: <what>", `library` naming what threw ("OpenUSD", "Hydra"), or
// "<library>: an unknown exception" for one that is not a std::exception.
template <typename Body>
  requires std::is_invocable_v<Body>
std::invoke_result_t<Body> AtEdge(std::string_view library, Body&& body) {
  try {
    return std::forward<Body>(body)();
  } catch (const std::exception& error) {
    return std::unexpected(
        core::Error(core::ErrorCode::kInternal,
                    std::format("{}: {}", library, error.what())));
  } catch (...) {
    return std::unexpected(
        core::Error(core::ErrorCode::kInternal,
                    std::format("{}: an unknown exception", library)));
  }
}

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_EDGE_H_
