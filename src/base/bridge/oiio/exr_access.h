// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the parts of the OpenImageIO bridge share to open an OpenEXR file and
// to set the attributes of its header: src/base/bridge/oiio/oiio.cc, which
// writes and reads the files, and src/base/bridge/oiio/add_layer.cc, which adds
// a layer to one. This part of the bridge is inside it, and no module sees it.

#pragma once

#include <OpenImageIO/imageio.h>
#include <OpenImageIO/nsversions.h>

#include <expected>
#include <memory>
#include <span>
#include <string_view>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::oiio {

// The error "cannot read '<file>': <reason>", with kUnavailable.
[[nodiscard]] core::Error CannotRead(std::string_view file,
                                     std::string_view reason);

// Opens the OpenEXR file `file` for reading. Fails with kNotFound when the
// file does not exist. Fails with kUnavailable when OpenImageIO cannot open
// it as an OpenEXR file.
[[nodiscard]] std::expected<std::unique_ptr<OIIO::ImageInput>, core::Error>
OpenExr(std::string_view file);

// Gives `spec` each of `attributes`. A string or an int goes in as OpenImageIO
// takes it. A double is stored as a double explicitly, since OpenImageIO would
// take it as a float.
void SetAttributes(OIIO::ImageSpec& spec,
                   std::span<const ExrAttribute> attributes);

}  // namespace umbra::base::bridge::oiio

UMBRA_ASSUME_NONNULL_END
