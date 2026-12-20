// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A render node's stage through the render delegate. It implements the
// service module's NodeStage (include/umbra/network/service/render_node.h) over
// a Session (include/umbra/render/frontend/session/session.h). The render
// node's service holds no Hydra. It syncs, commits and renders each frame
// through this stage.
//
// The session takes its products' passes from the coordinator node, through the
// service's ProductPasses. It holds each frame back from the devices until
// the service commits the frame. So the host syncs a frame while the
// devices render the one before. The session writes nothing: the
// coordinator node folds the films and writes the files.
//
// This file lives in the app, which wires the two modules for `umbra join`.
// So neither module depends on the other. The render node's service, which
// the coordinator node's tests drive too, holds no Hydra. The render delegate
// knows nothing of the network.

#pragma once

#include <expected>
#include <memory>
#include <span>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/network/service/render_node.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// Opens the stage of the file `scene` as a render node's stage on
// `devices`. `settings` is the path of the RenderSettings prim, or empty
// for the stage's own. The stage takes its products' passes from `passes`,
// and commits each frame when the service asks. `devices` and `passes`
// outlive the stage. The stage's identity digests the stage's layers and
// the color configuration. Its figures are the session's. Fails as
// render::frontend::session::OpenSession does.
[[nodiscard]] std::expected<std::unique_ptr<network::service::NodeStage>,
                            base::core::Error>
OpenNodeStage(std::string_view scene, std::string_view settings,
              contract::pass::ProductPasses& passes,
              std::span<device::pipeline::Device* const> devices);

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END
