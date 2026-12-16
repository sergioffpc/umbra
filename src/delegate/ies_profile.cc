// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The read of an IES profile: the file through Ar, its photometry and its
// TILT data through their parsers. What a profile is, its type C angles and
// its power are explained in src/delegate/ies_profile.h.
//
// How a profile is read:
//   1. Open the resolved asset through Ar and read all its text.
//   2. Parse its photometry from the text (src/delegate/ies_photometry.h).
//   3. Read the TILT line from the same text: none, the included data, or
//      the TILT file Ar resolves next to the profile. TILT data that does
//      not read is reported, and the profile is kept without it.
// Every exception Ar throws is caught and becomes the reason the profile, or
// its TILT data, is not read.

#include "ies_profile.h"

#include <pxr/pxr.h>
#include <pxr/usd/ar/asset.h>
#include <pxr/usd/ar/resolvedPath.h>
#include <pxr/usd/ar/resolver.h>

#include <exception>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "ies_photometry.h"
#include "ies_tilt.h"

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

namespace {

// Why a profile, or its TILT data, is not read.
using Failure = std::unexpected<std::string>;

// The text of the asset at `resolved`, or none when it cannot be opened or
// read whole. Through Ar, so a profile inside a package reads too.
std::optional<std::string> ReadAsset(const std::string& resolved) {
  const std::shared_ptr<pxr::ArAsset> asset =
      pxr::ArGetResolver().OpenAsset(pxr::ArResolvedPath(resolved));
  if (asset == nullptr) {
    return std::nullopt;
  }
  std::string text(asset->GetSize(), '\0');
  if (asset->Read(text.data(), text.size(), 0) != text.size()) {
    return std::nullopt;
  }
  return text;
}

// The TILT data of the TILT file `name`, which Ar resolves next to the
// profile at `resolved`, as a path relative to it. Fails with why when it
// does not resolve, cannot be opened, or does not parse.
std::expected<IesTilt, std::string> ReadTiltFile(const std::string& name,
                                                 const std::string& resolved) {
  const pxr::ArResolver& resolver = pxr::ArGetResolver();
  const pxr::ArResolvedPath file = resolver.Resolve(
      resolver.CreateIdentifier(name, pxr::ArResolvedPath(resolved)));
  if (file.empty()) {
    return Failure(std::format("its TILT file {} does not resolve", name));
  }
  const std::optional<std::string> text = ReadAsset(file.GetPathString());
  if (!text.has_value()) {
    return Failure(std::format("its TILT file {} cannot be opened", name));
  }
  auto tilt = ParseIesTiltFile(*text);
  if (!tilt.has_value()) {
    return Failure(std::format("its TILT file {}: {}", name, tilt.error()));
  }
  return tilt;
}

// The TILT data of the profile `text`, which Ar resolved to `resolved`:
// none for TILT=NONE. Fails with why when the line or its data does not
// parse, or the TILT file does not read.
std::expected<std::optional<IesTilt>, std::string> ReadTilt(
    const std::string& text, const std::string& resolved) {
  auto line = ParseIesTiltLine(text);
  if (!line.has_value()) {
    return Failure(std::move(line.error()));
  }
  if (auto* const included = std::get_if<IesTilt>(&*line)) {
    return std::move(*included);
  }
  if (const auto* const file = std::get_if<IesTiltFile>(&*line)) {
    return ReadTiltFile(file->name, resolved);
  }
  return std::nullopt;
}

// Reads the TILT data of the profile `text`, which Ar resolved to
// `resolved`, into `tilt`; why it is not read, or empty. Catches what Ar
// throws, so that a TILT file that fails never loses the profile.
std::string ReadTiltInto(const std::string& text, const std::string& resolved,
                         std::optional<IesTilt>& tilt) {
  try {
    auto read = ReadTilt(text, resolved);
    if (!read.has_value()) {
      return std::move(read.error());
    }
    tilt = std::move(*read);
    return {};
  } catch (const std::exception& error) {
    return std::format("its TILT data cannot be read ({})", error.what());
  }
}

}  // namespace

std::expected<ReadProfile, std::string> ReadIesProfile(
    const std::string& resolved) {
  try {
    const std::optional<std::string> text = ReadAsset(resolved);
    if (!text.has_value()) {
      return Failure("it cannot be opened");
    }
    auto photometry = ParseIesPhotometry(*text);
    if (!photometry.has_value()) {
      return Failure(std::move(photometry.error()));
    }
    ReadProfile read{.profile = std::move(*photometry), .tilt_not_read = {}};
    read.tilt_not_read = ReadTiltInto(*text, resolved, read.profile.tilt);
    return read;
  } catch (const std::exception& error) {
    return Failure(std::format("it cannot be opened ({})", error.what()));
  }
}

}  // namespace umbra::delegate::internal
