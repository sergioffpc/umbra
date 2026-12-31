// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the OpenImageIO bridge puts a whole file in place, in this order:
//
// 1. Create the file's missing parent directories.
// 2. Have the caller write the temporary file.
// 3. Flush the temporary file, and read its size.
// 4. Rename it over the file.
// 5. Flush every directory of the file's path, from the inside out.
//
// When a step fails, the steps after it do not run, and the temporary file is
// removed. include/umbra/base/bridge/oiio/oiio.h says why the order is this
// one.

#include "whole_file.h"

#include <cerrno>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <system_error>

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/quantity.h"

// open, fsync and close are POSIX's.
#include <fcntl.h>
#include <unistd.h>

namespace umbra::base::bridge::oiio {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

namespace {

// Flushes the file or the directory at `path`: waits until the disk has what
// the system holds of it in memory. For a directory, that is the list of the
// names in it. A signal that interrupts it makes it start over (EINTR). Returns
// the system's error, which is empty on success.
std::error_code Flush(const std::filesystem::path& path) {
  const auto open_once = [&path] {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): POSIX's open.
    return open(path.c_str(), O_RDONLY | O_CLOEXEC);
  };
  int descriptor = open_once();
  while (descriptor < 0 && errno == EINTR) {
    descriptor = open_once();
  }
  if (descriptor < 0) {
    return {errno, std::system_category()};
  }
  int flushed = fsync(descriptor);
  while (flushed != 0 && errno == EINTR) {
    flushed = fsync(descriptor);
  }
  std::error_code error;
  if (flushed != 0) {
    error = {errno, std::system_category()};
  }
  close(descriptor);
  return error;
}

// Flushes the name of the file at `target`, the path of the file `file`. The
// directory of the file holds that name. The directory is itself a name in the
// one above it, and may be as new as the file. So every directory of the path
// is flushed, from the inside out. For "run/images/x.exr", they are
// "run/images", "run" and ".".
//
// Three errors of a directory are passed over, and the file still counts as
// written:
// - EINVAL: its file system cannot flush a directory;
// - EACCES: umbra may not read it, so it cannot open it to flush it;
// - EROFS: its file system is read-only, so it holds no new name.
// After the first two, the system writes the name to the disk in its own time.
// Fails with kUnavailable and the system's reason on any other error.
std::expected<void, Error> FlushName(std::string_view file,
                                     const std::filesystem::path& target) {
  std::filesystem::path path = target;
  while (path.has_relative_path() && path != ".") {
    path = path.has_parent_path() ? path.parent_path() : ".";
    const std::error_code error = Flush(path);
    if (error && error != std::errc::invalid_argument &&
        error != std::errc::permission_denied &&
        error != std::errc::read_only_file_system) {
      return std::unexpected(
          CannotWrite(file, std::format("cannot flush the directory '{}': {}",
                                        path.string(), error.message())));
    }
  }
  return {};
}

// Renames `temporary`, a file written whole, over `target`, the path of the
// file `file`. It flushes the content before the rename, and the new name after
// it. Gives the file's size in bytes. Fails with kUnavailable and the
// system's reason.
std::expected<quantity::Bytes, Error> Replace(
    std::string_view file, const std::filesystem::path& temporary,
    const std::filesystem::path& target) {
  std::error_code error = Flush(temporary);
  std::uintmax_t size = 0;
  if (!error) {
    // The size is read before the rename, while no other process can have
    // replaced the file. So it counts the bytes the rename puts in place.
    size = std::filesystem::file_size(temporary, error);
  }
  if (!error) {
    std::filesystem::rename(temporary, target, error);
  }
  if (error) {
    return std::unexpected(CannotWrite(file, error.message()));
  }
  return FlushName(file, target).transform([size] {
    return quantity::Bytes(size);
  });
}

}  // namespace

Error CannotWrite(std::string_view file, std::string_view reason) {
  return {ErrorCode::kUnavailable,
          std::format("cannot write '{}': {}", file, reason)};
}

std::expected<quantity::Bytes, Error> WriteThenRename(
    std::string_view file, const FileWriting& write) {
  const std::filesystem::path target(file);
  const std::filesystem::path temporary(std::string(file) + ".tmp");
  std::error_code error;
  if (target.has_parent_path()) {
    std::filesystem::create_directories(target.parent_path(), error);
    if (error) {
      return std::unexpected(CannotWrite(file, error.message()));
    }
  }
  std::expected<void, Error> written;
  try {
    written = write(temporary);
  } catch (const std::exception& exception) {
    written = std::unexpected(CannotWrite(file, exception.what()));
  }
  auto bytes =
      written.and_then([&] { return Replace(file, temporary, target); });
  if (!bytes.has_value()) {
    std::filesystem::remove(temporary, error);
  }
  return bytes;
}

}  // namespace umbra::base::bridge::oiio
