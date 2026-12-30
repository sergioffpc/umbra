// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra's commands report their errors, read their shared options and
// initialize the libraries. apps/umbra/commands/command.h says what they share.
//
// The cluster token is a secret text that the machines of a cluster share
// (include/umbra/network/transport/token.h). A command reads it before any
// thread starts. `umbra render` reads it before its fork. The steps are:
//
// 1. Read --cluster-token-file, when given:
//    a. Open the file.
//    b. Check the file through its descriptor, so that the file checked is the
//       file read. A path could name another file a moment later. It must be a
//       regular file that neither its group nor others may read, write or run.
//       OpenSSH asks the same of a private key.
//    c. Read at most kMaxTokenBytes and a line break.
// 2. Otherwise, read UMBRA_CLUSTER_TOKEN. Both at once are refused. So a
//    variable set for something else never silently replaces the file, or
//    conflicts with it.
// 3. Turn the text into a cluster token
//    (network::transport::ClusterToken::FromText), and wipe the buffer that
//    held the file's text.

#include "commands/command.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "command_line.h"
#include "umbra/base/bridge/embree/embree.h"
#include "umbra/base/bridge/ffmpeg/ffmpeg.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/bridge/ocio/ocio.h"
#include "umbra/base/bridge/oidn/oidn.h"
#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/bridge/openpgl/openpgl.h"
#include "umbra/base/bridge/opensubdiv/opensubdiv.h"
#include "umbra/base/bridge/openvdb/openvdb.h"
#include "umbra/base/bridge/osl/osl.h"
#include "umbra/base/bridge/sodium/sodium.h"
#include "umbra/base/bridge/usd/usd.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/network/discovery/cluster.h"
#include "umbra/network/transport/token.h"
#include "umbra/render/frontend/session/session.h"

namespace umbra::commands {

using base::core::Error;
using base::core::ErrorCode;
using base::diagnostic::LogLevel;

int UsageError(const Error& error) {
  base::diagnostic::Log(LogLevel::kError, base::diagnostic::LogComponent::kCore,
                        error.message());
  return kExitUsage;
}

int Failure(const Error& error) {
  base::diagnostic::Log(LogLevel::kFatal, base::diagnostic::LogComponent::kCore,
                        error.message());
  return kExitFailure;
}

int Refused(const Error& error) {
  return error.code() == ErrorCode::kInvalidArgument ? UsageError(error)
                                                     : Failure(error);
}

std::expected<void, Error> InitializeLibraries() {
  return base::bridge::sodium::Initialize()
      .and_then(base::bridge::ocio::Initialize)
      .and_then(base::bridge::oiio::Initialize)
      .and_then(base::bridge::oidn::Initialize)
      .and_then(base::bridge::openpgl::Initialize)
      .and_then(base::bridge::openvdb::Initialize)
      .and_then(base::bridge::opensubdiv::Initialize)
      .and_then(base::bridge::embree::Initialize)
      .and_then(base::bridge::usd::Initialize)
      .and_then(base::bridge::osl::Initialize)
      .and_then(base::bridge::ffmpeg::Initialize);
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

std::string SceneCommand(std::string_view command, std::string_view scene,
                         std::string_view settings, std::string_view root) {
  std::string line = std::format("umbra {} {}", command, scene);
  if (!settings.empty()) {
    line += std::format(" --render-settings={}", settings);
  }
  if (root != coordinator::directory::kDefaultRoot) {
    line += std::format(" --root={}", root);
  }
  return line;
}

std::expected<render::frontend::session::RenderPlan, int> ReadScenePlan(
    std::string_view scene, std::string_view settings) {
  const auto found =
      render::frontend::session::FindRenderSettings(scene, settings);
  if (!found.has_value()) {
    return std::unexpected(Failure(found.error()));
  }
  if (!found->has_value()) {
    return std::unexpected(UsageError(found->error()));
  }
  auto plan = render::frontend::session::ReadRenderPlan(scene, **found);
  if (!plan.has_value()) {
    return std::unexpected(Failure(plan.error()));
  }
  return std::move(*plan);
}

namespace {

// The error `error` of an option of `command`, led by the command's name.
Error OptionError(const cli::ParsedCommand& command, std::string_view error) {
  return {ErrorCode::kInvalidArgument,
          std::format("{}: {}", command.name(), error)};
}

// Closes a file descriptor when it goes out of scope.
class FileDescriptor {
 public:
  // Owns `descriptor`, which may be -1 for none.
  explicit FileDescriptor(int descriptor) : descriptor_(descriptor) {}
  FileDescriptor(const FileDescriptor&) = delete;
  FileDescriptor& operator=(const FileDescriptor&) = delete;
  FileDescriptor(FileDescriptor&&) = delete;
  FileDescriptor& operator=(FileDescriptor&&) = delete;
  // Closes the descriptor, unless it is -1.
  ~FileDescriptor() {
    if (descriptor_ >= 0) {
      close(descriptor_);
    }
  }

  // The descriptor, or -1.
  [[nodiscard]] int get() const { return descriptor_; }

 private:
  // See get().
  int descriptor_;
};

// Why the file open as `descriptor` may not hold a cluster token. The
// file is not a regular file, or its group or others have some permission
// on it. The result is none when only the file's owner may access it.
std::optional<std::string> WhyNotOwnersAlone(int descriptor) {
  struct stat status {};
  if (fstat(descriptor, &status) != 0) {
    return std::system_category().message(errno);
  }
  if (!S_ISREG(status.st_mode)) {
    return "not a regular file";
  }
  constexpr mode_t kOthers = S_IRWXG | S_IRWXO;
  if ((status.st_mode & kOthers) != 0) {
    return std::format(
        "its mode is {:04o}, which gives others than its owner access to "
        "it; make it 0600 (chmod 600)",
        status.st_mode & 07777U);
  }
  return std::nullopt;
}

// Reads the file open as `descriptor` into `buffer`, until the file ends
// or `buffer` is full. Returns how many bytes it read. Fails with the
// system's message.
std::expected<std::size_t, std::string> ReadInto(int descriptor,
                                                 std::span<char> buffer) {
  std::size_t length = 0;
  while (length < buffer.size()) {
    const auto rest = buffer.subspan(length);
    const auto count = read(descriptor, rest.data(), rest.size());
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count < 0) {
      return std::unexpected(std::system_category().message(errno));
    }
    if (count == 0) {
      break;
    }
    length += static_cast<std::size_t>(count);
  }
  return length;
}

// The cluster token in the file at `path`, which only its owner may
// access. Fails with kInvalidArgument, naming the path, when the file
// cannot be opened or read, WhyNotOwnersAlone gives a reason, or the file
// holds no valid cluster token.
std::expected<network::transport::ClusterToken, Error> ReadTokenFile(
    std::string_view path) {
  const auto failed = [path](std::string_view why) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("--cluster-token-file: {}: {}", path, why)));
  };
  const std::string name(path);
  // POSIX's open takes a file's mode as a variadic argument only when it
  // creates the file, and O_RDONLY never does.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): see above.
  const FileDescriptor file(open(name.c_str(), O_RDONLY | O_CLOEXEC));
  if (file.get() < 0) {
    return failed(std::system_category().message(errno));
  }
  if (const auto why = WhyNotOwnersAlone(file.get()); why.has_value()) {
    return failed(*why);
  }
  // The buffer holds the longest token, a line break of two bytes, and one
  // byte more. The extra byte tells a file too long from one that fits.
  std::array<char, network::transport::kMaxTokenBytes + 3> buffer{};
  const auto length = ReadInto(file.get(), buffer);
  if (!length.has_value()) {
    return failed(length.error());
  }
  auto token = network::transport::ClusterToken::FromText(
      std::string_view(buffer.data(), *length));
  base::bridge::sodium::Wipe(std::as_writable_bytes(std::span(buffer)));
  if (!token.has_value()) {
    return failed(token.error().message());
  }
  return std::move(*token);
}

// The cluster token of `command`, whose cluster is `cluster` or none. The
// cluster token comes from --cluster-token-file or UMBRA_CLUSTER_TOKEN, or
// is none. Fails as ParseClusterOptions does.
std::expected<std::optional<network::transport::ClusterToken>, Error>
ParseToken(const cli::ParsedCommand& command,
           const std::optional<network::discovery::ClusterName>& cluster) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read at startup, before threads.
  const char* const variable = std::getenv(kClusterTokenVariable);
  if (command.Count("cluster-token-file") > 0) {
    if (!cluster.has_value()) {
      return std::unexpected(
          OptionError(command, "--cluster-token-file needs --cluster"));
    }
    if (variable != nullptr) {
      return std::unexpected(OptionError(
          command, std::format("both {} and --cluster-token-file give a "
                               "cluster token; unset {} or drop the option",
                               kClusterTokenVariable, kClusterTokenVariable)));
    }
    auto token = ReadTokenFile(command.Value("cluster-token-file"));
    if (!token.has_value()) {
      return std::unexpected(OptionError(command, token.error().message()));
    }
    return std::move(*token);
  }
  if (variable == nullptr) {
    return std::nullopt;
  }
  auto token = network::transport::ClusterToken::FromText(variable);
  if (!token.has_value()) {
    return std::unexpected(OptionError(
        command,
        std::format("{}: {}", kClusterTokenVariable, token.error().message())));
  }
  return std::move(*token);
}

// Reads the --interface and --port of `command` into `options`, whose
// cluster is already read. Fails as ParseClusterOptions does.
std::expected<void, Error> ParseNetworkOptions(
    const cli::ParsedCommand& command, ClusterOptions& options) {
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
  return {};
}

}  // namespace

std::expected<ClusterOptions, Error> ParseClusterOptions(
    const cli::ParsedCommand& command) {
  ClusterOptions options;
  if (command.Count("cluster") > 0) {
    auto name =
        network::discovery::ClusterName::FromText(command.Value("cluster"));
    if (!name.has_value()) {
      return std::unexpected(OptionError(
          command, std::format("--cluster: {}", name.error().message())));
    }
    options.cluster = std::move(*name);
  }
  if (auto parsed = ParseNetworkOptions(command, options);
      !parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  auto token = ParseToken(command, options.cluster);
  if (!token.has_value()) {
    return std::unexpected(token.error());
  }
  options.token = std::move(*token);
  return options;
}

void WarnOpenCluster(const ClusterOptions& options, ClusterEnd end) {
  if (!options.cluster.has_value() || options.token.has_value()) {
    return;
  }
  const std::string_view open =
      end == ClusterEnd::kCoordinatorNode
          ? "any machine that reaches this coordinator node can join it as a "
            "render node"
          : "any machine on the network can pose as its coordinator node";
  UMBRA_LOG_WARNING(kCluster,
                    "Cluster '{}' has no cluster token: {}; set {} or "
                    "--cluster-token-file on every machine of it, and keep "
                    "it on a private network or VPN",
                    *options.cluster, open, kClusterTokenVariable);
}

base::bridge::json::Object DryRunHead(std::string_view scene,
                                      std::string settings,
                                      const std::filesystem::path& directory) {
  base::core::Build build = base::core::ThisBuild();
  return {
      {.name = "version", .value = std::move(build.version)},
      {.name = "commit", .value = std::move(build.commit)},
      {.name = "scene", .value = std::filesystem::path(scene).stem().string()},
      {.name = "settings", .value = std::move(settings)},
      {.name = "directory", .value = AbsoluteText(directory)},
  };
}

std::string AbsoluteText(const std::filesystem::path& path) {
  std::error_code error;
  const std::filesystem::path absolute = std::filesystem::absolute(path, error);
  return (error ? path : absolute).lexically_normal().string();
}

int PrintDryRunLine(const base::bridge::json::Value& line) {
  const auto serialized = base::bridge::json::Serialize(line);
  if (!serialized.has_value()) {
    return Failure(serialized.error());
  }
  std::print(stdout, "{}\n", *serialized);
  return kExitSuccess;
}

}  // namespace umbra::commands
