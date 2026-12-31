// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a prim's data is found in the terminal scene index.
// src/render/frontend/delegate/scene_index.h says what that is.
//
// 1. The scene delegate knows the render index, and the render index knows its
//    terminal scene index.
// 2. The terminal scene index gives the data of the prim at the path. It is
//    returned as it is, and nothing of it is read yet.

#include "scene_index.h"

#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/usd/sdf/path.h>

namespace umbra::render::frontend::delegate {

pxr::HdContainerDataSourceHandle PrimDataSource(pxr::HdSceneDelegate& delegate,
                                                const pxr::SdfPath& prim_id) {
  const pxr::HdSceneIndexBaseRefPtr terminal =
      delegate.GetRenderIndex().GetTerminalSceneIndex();
  return terminal == nullptr ? nullptr : terminal->GetPrim(prim_id).dataSource;
}

}  // namespace umbra::render::frontend::delegate
