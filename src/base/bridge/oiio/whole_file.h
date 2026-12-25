// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The write of a file that is whole or not there, for every kind of file that
// the OpenImageIO bridge writes. "Crash-safe writes" in
// include/umbra/base/bridge/oiio/oiio.h explains the method: a temporary file,
// a rename, and a flush to the disk before and after it. This part of the
// bridge knows nothing of images. The caller writes the temporary file.

#pragma once

#include <expected>
#include <filesystem>
#include <functional>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::oiio {

// The error "cannot write '<file>': <reason>", with kUnavailable.
[[nodiscard]] core::Error CannotWrite(std::string_view file,
                                      std::string_view reason);

// Writes the content of a file to the path it is given, and closes it. It may
// throw.
using FileWriting = std::function<std::expected<void, core::Error>(
    const std::filesystem::path& path)>;

// Writes the file `file` whole or not at all, and gives its size in bytes. It
// creates the missing parent directories. `write` writes the temporary file
// `<file>.tmp`, which is then flushed and renamed over `file`. When this
// returns a size, the disk has the file under its name, on a file system that
// can flush a directory.
//
// It catches what `write` throws. Fails with kUnavailable and the reason, from
// `write` or from the system. The temporary file is then removed, and `file`
// stays as it was. Only when the flush of a directory fails, which comes after
// the rename, is the new file already in place.
[[nodiscard]] std::expected<quantity::Bytes, core::Error> WriteThenRename(
    std::string_view file, const FileWriting& write);

}  // namespace umbra::base::bridge::oiio

UMBRA_ASSUME_NONNULL_END
