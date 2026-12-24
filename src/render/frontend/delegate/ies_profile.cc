// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How an IES profile is read. src/render/frontend/delegate/ies_profile.h
// explains what a profile is, its angles and its power.
//
// 1. Open the file and read all its text, through Ar, the part of OpenUSD that
//    finds and opens files.
// 2. Read the intensities from the text
//    (include/umbra/render/frontend/ies/ies_photometry.h), and fill the
//    profile's host copy with them.
// 3. Read the TILT line from the same text
//    (include/umbra/render/frontend/ies/ies_tilt.h). It says that there is no
//    TILT data, or it is followed by the data, or it names a file that holds
//    them. Ar looks for that file next to the profile. When the data cannot be
//    read, that is reported, and the profile is kept without them.
//
// Ar may throw an exception. The read catches each one, and it becomes the
// reason that the profile, or its TILT data, is not read.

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

#include "umbra/render/frontend/ies/ies_photometry.h"
#include "umbra/render/frontend/ies/ies_tilt.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

namespace {

// The reason a profile, or its TILT data, is not read.
using Failure = std::unexpected<std::string>;

// Reads the text of the asset at `resolved`. Returns none when the asset
// does not open or does not read whole. It reads through Ar, so a profile
// inside a package reads too.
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

// Reads the TILT data of the TILT file `name`. Ar resolves `name` as a path
// relative to the profile at `resolved`. Fails with the reason when the
// TILT file does not resolve, does not open, or does not parse.
std::expected<ies::IesTilt, std::string> ReadTiltFile(
    const std::string& name, const std::string& resolved) {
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
  auto tilt = ies::ParseIesTiltFile(*text);
  if (!tilt.has_value()) {
    return Failure(std::format("its TILT file {}: {}", name, tilt.error()));
  }
  return tilt;
}

// Reads the TILT data of the profile `text`, which Ar resolved to
// `resolved`. Returns none for TILT=NONE. Fails with the reason when the
// TILT line or its data does not parse, or the TILT file does not read.
std::expected<std::optional<ies::IesTilt>, std::string> ReadTilt(
    const std::string& text, const std::string& resolved) {
  auto line = ies::ParseIesTiltLine(text);
  if (!line.has_value()) {
    return Failure(std::move(line.error()));
  }
  if (auto* const included = std::get_if<ies::IesTilt>(&*line)) {
    return std::move(*included);
  }
  if (const auto* const file = std::get_if<ies::IesTiltFile>(&*line)) {
    return ReadTiltFile(file->name, resolved);
  }
  return std::nullopt;
}

// Reads the TILT data of the profile `text` into `tilt`. Ar resolved the
// profile to `resolved`. Returns the reason the TILT data is not read, or
// empty. Catches what Ar throws, so a failed TILT file never loses the
// profile.
std::string ReadTiltInto(const std::string& text, const std::string& resolved,
                         std::optional<ies::IesTilt>& tilt) {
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

// Returns the host copy of `photometry`, with the same angles, candelas and
// power. It is unnormalized and holds no TILT data.
scene::IesProfile HostCopyOf(ies::IesPhotometry photometry) {
  return {
      .vertical_angles = std::move(photometry.vertical_angles),
      .horizontal_angles = std::move(photometry.horizontal_angles),
      .candelas = std::move(photometry.candelas),
      .power = photometry.power,
      .normalization = scene::Normalization::kUnnormalized,
      .tilt = std::nullopt,
  };
}

}  // namespace

std::expected<ReadProfile, std::string> ReadIesProfile(
    const std::string& resolved) {
  try {
    const std::optional<std::string> text = ReadAsset(resolved);
    if (!text.has_value()) {
      return Failure("it cannot be opened");
    }
    auto photometry = ies::ParseIesPhotometry(*text);
    if (!photometry.has_value()) {
      return Failure(std::move(photometry.error()));
    }
    ReadProfile read{
        .profile = HostCopyOf(std::move(*photometry)),
        .tilt_not_read = {},
    };
    read.tilt_not_read = ReadTiltInto(*text, resolved, read.profile.tilt);
    return read;
  } catch (const std::exception& error) {
    return Failure(std::format("it cannot be opened ({})", error.what()));
  }
}

}  // namespace umbra::render::frontend::delegate
