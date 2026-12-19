// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a prim's data source is found.
//
// 1. The scene delegate's render index gives its terminal scene index, the
//    last of the chain the session inserted.
// 2. The terminal scene index is asked for the prim at the path. Its
//    container data source is returned as it is, unread.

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
