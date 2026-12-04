// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A render node's stage through the render delegate: the remote module's
// NodeStage (include/umbra/remote/render_node.h) over a Session
// (include/umbra/delegate/session.h), so that the render node's service,
// which holds no Hydra, syncs, commits and renders each frame through it.
//
// The session it opens takes its products' passes from the coordinator,
// through the service's ProductPasses, and holds each frame from the
// devices until the service commits it, so that the host syncs a frame
// while the devices render the one before. It writes nothing: the
// coordinator folds the films and writes the files.
//
// It lives in the delegate, which depends on the remote module for it, and
// not in the remote module, so that the render node's service, which the
// coordinator's tests drive too, holds no Hydra; nor in the app, so that the
// tests of a whole run open a render node's stage as `umbra render-node`
// does. The delegate is a render node's renderer, and this is its face to
// the service.

#ifndef UMBRA_DELEGATE_NODE_STAGE_H_
#define UMBRA_DELEGATE_NODE_STAGE_H_

#include <expected>
#include <memory>
#include <span>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/device.h"
#include "umbra/device/product_passes.h"
#include "umbra/remote/render_node.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate {

// Opens the stage of the file `scene` with the RenderSettings prim at
// `settings`, empty for the stage's, on `devices`, which outlive it, as a
// render node's stage: its products' passes from `passes`, which outlives
// it, and each frame committed when the service asks. Its identity digests
// the stage's layers and the color configuration; its figures are the
// session's. Fails as OpenSession does.
[[nodiscard]] std::expected<std::unique_ptr<remote::NodeStage>, core::Error>
OpenNodeStage(std::string_view scene, std::string_view settings,
              device::ProductPasses& passes,
              std::span<device::Device* const> devices);

}  // namespace umbra::delegate

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_NODE_STAGE_H_
