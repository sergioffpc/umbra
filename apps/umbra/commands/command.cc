// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra's commands report their errors, read their shared options and
// initialize the libraries. See apps/umbra/commands/command.h for what
// they share.

#include "commands/command.h"

#include <cstddef>
#include <expected>
#include <format>
#include <string>
#include <string_view>

#include "command_line.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/discovery/cluster.h"
#include "umbra/ext/embree/embree.h"
#include "umbra/ext/ffmpeg/ffmpeg.h"
#include "umbra/ext/ocio/ocio.h"
#include "umbra/ext/oidn/oidn.h"
#include "umbra/ext/oiio/oiio.h"
#include "umbra/ext/opensubdiv/opensubdiv.h"
#include "umbra/ext/openvdb/openvdb.h"
#include "umbra/ext/osl/osl.h"
#include "umbra/ext/usd/usd.h"

namespace umbra::commands {

using core::Error;
using core::ErrorCode;
using core::LogLevel;

int UsageError(const Error& error) {
  core::Log(LogLevel::kError, core::LogComponent::kCore, error.message());
  return kExitUsage;
}

int Failure(const Error& error) {
  core::Log(LogLevel::kFatal, core::LogComponent::kCore, error.message());
  return kExitFailure;
}

int Refused(const Error& error) {
  return error.code() == ErrorCode::kInvalidArgument ? UsageError(error)
                                                     : Failure(error);
}

std::expected<void, Error> InitializeLibraries() {
  return ext::ocio::Initialize()
      .and_then(ext::oiio::Initialize)
      .and_then(ext::oidn::Initialize)
      .and_then(ext::openvdb::Initialize)
      .and_then(ext::opensubdiv::Initialize)
      .and_then(ext::embree::Initialize)
      .and_then(ext::usd::Initialize)
      .and_then(ext::osl::Initialize)
      .and_then(ext::ffmpeg::Initialize);
}

std::string ShortCommit(std::string_view commit) {
  constexpr std::size_t kShortLength = 12;
  constexpr std::string_view kDirty = "-dirty";
  if (commit == "unknown" || commit.empty()) {
    return {};
  }
  const std::string_view suffix =
      commit.ends_with(kDirty) ? kDirty : std::string_view();
  return std::string(commit.substr(0, kShortLength)) + std::string(suffix);
}

std::expected<std::string_view, Error> SceneOf(
    const cli::ParsedCommand& command) {
  const auto scenes = command.arguments();
  if (scenes.size() != 1) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        scenes.empty()
            ? std::format("missing the scene; see 'umbra {} -h'",
                          command.name())
            : std::format("umbra {} takes one scene, not {}; see 'umbra {} "
                          "-h'",
                          command.name(), scenes.size(), command.name())));
  }
  return scenes.front();
}

namespace {

// `error` of `command`'s option, led by the command's name.
Error OptionError(const cli::ParsedCommand& command, std::string_view error) {
  return {ErrorCode::kInvalidArgument,
          std::format("{}: {}", command.name(), error)};
}

}  // namespace

std::expected<ClusterOptions, Error> ParseClusterOptions(
    const cli::ParsedCommand& command) {
  ClusterOptions options;
  if (command.Count("cluster") > 0) {
    const std::string_view name = command.Value("cluster");
    if (auto checked = discovery::CheckClusterName(name);
        !checked.has_value()) {
      return std::unexpected(OptionError(
          command, std::format("--cluster: {}", checked.error().message())));
    }
    options.cluster = name;
  }
  if (command.Count("interface") > 0) {
    if (!options.cluster.has_value()) {
      return std::unexpected(
          OptionError(command, "--interface needs --cluster"));
    }
    options.interface = command.Value("interface");
  }
  if (command.Count("port") > 0) {
    if (!options.cluster.has_value()) {
      return std::unexpected(OptionError(command, "--port needs --cluster"));
    }
    auto port = cli::ParsePort(command.Value("port"), "--port");
    if (!port.has_value()) {
      return std::unexpected(OptionError(command, port.error().message()));
    }
    options.port = *port;
  }
  return options;
}

}  // namespace umbra::commands
