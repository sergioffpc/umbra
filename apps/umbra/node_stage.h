// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stage of a render node, as the network sees it. A stage is an open scene
// (include/umbra/render/frontend/session/session.h). A render node is a process
// that renders the scene on its machine's devices, for the coordinator node
// that directs the render (include/umbra/network/service/render_node.h).
//
// The problem. Two modules of umbra each do half of a render node's work. The
// service talks to the coordinator node: it learns which frame to render, and
// asks for the work. The session reads the scene through OpenUSD, and has the
// devices render it. Neither module should need the other. The service then
// links no OpenUSD, and its tests need no scene. The session knows nothing of
// the network.
//
// The solution. The service declares what it asks of a stage, as the interface
// NodeStage. This file implements it with a Session:
//
//   service ──▶ NodeStage ──▶ Session ──▶ devices
//   (network)   (this file)   (OpenUSD)
//
// It lives in the app, the one place that knows both modules. `umbra join` uses
// it, and so does the render node that `umbra render` starts.
//
// What crosses. A pass is one sample of every pixel. The session takes the
// passes of each image from the coordinator node, through the service's
// ProductPasses, and gives back what the devices rendered the same way
// (include/umbra/contract/pass/product_passes.h). It writes no file: the
// coordinator node adds up the results and writes the images.
//
// One frame ahead. The host reads a frame while the devices still render the
// one before. So the session holds a frame back from the devices until the
// service commits it.

#pragma once

#include <expected>
#include <memory>
#include <span>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/service/render_node.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// Opens the scene of `run` as a render node's stage, which renders on
// `devices`. The arguments are:
// - `run`, which names the scene's file, the path of the RenderSettings prim
//   (the object in the scene that says what to render; empty picks the one
//   that the stage names), and the image tile order of every product;
// - `passes`, where the passes of each image come from. The passes and the
//   devices outlive the stage.
//
// The stage's identity is a digest of its files and of the color
// configuration. Its figures are those that the session measured. Fails as
// render::frontend::session::OpenSession does.
[[nodiscard]] std::expected<std::unique_ptr<network::service::NodeStage>,
                            base::core::Error>
OpenNodeStage(const network::protocol::RunMessage& run,
              contract::pass::ProductPasses& passes,
              std::span<device::pipeline::Device* const> devices);

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END
