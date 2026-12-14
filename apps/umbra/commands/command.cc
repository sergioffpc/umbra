// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra's commands report their errors, read their shared options and
// initialize the libraries. See apps/umbra/commands/command.h for what
// they share.
//
// The cluster token is read before any thread starts, `umbra render`'s
// before its fork:
// 1. From --cluster-token-file: the file is opened, then checked through
//    its descriptor, so that the file checked is the file read: a regular
//    file that neither its group nor others may read, write or run, as
//    OpenSSH asks of a private key; then read, kMaxTokenBytes and a line
//    break at most.
// 2. Or from UMBRA_CLUSTER_TOKEN; both at once are refused, so that a
//    stray variable never silently stands for the file or against it.
// 3. The text becomes a token (cluster::ClusterToken::FromText), and the
//    buffer it was read into is wiped.

#include "commands/command.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "command_line.h"
#include "umbra/cluster/token.h"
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
#include "umbra/ext/sodium/sodium.h"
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
  return ext::sodium::Initialize()
      .and_then(ext::ocio::Initialize)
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

// Closes a file descriptor when it goes out of scope.
class FileDescriptor {
 public:
  // Owns `descriptor`, which may be -1, none.
  explicit FileDescriptor(int descriptor) : descriptor_(descriptor) {}
  FileDescriptor(const FileDescriptor&) = delete;
  FileDescriptor& operator=(const FileDescriptor&) = delete;
  FileDescriptor(FileDescriptor&&) = delete;
  FileDescriptor& operator=(FileDescriptor&&) = delete;
  // Closes it, unless it is none.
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

// Why the file open as `descriptor` may not hold a token: it is not a
// regular file, or its group or others have any permission on it; none
// when only its owner may access it.
std::optional<std::string> WhyNotOwnersAlone(int descriptor) {
  struct stat status{};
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

// Reads the file open as `descriptor` into `buffer`, until it ends or
// `buffer` is full: how many bytes it read. Fails with the system's
// message.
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

// The token of the file at `path`, which only its owner may access. Fails
// with kInvalidArgument, naming the path, when it cannot be opened or
// read, WhyNotOwnersAlone has a reason, or it holds no token.
std::expected<cluster::ClusterToken, Error> ReadTokenFile(
    std::string_view path) {
  const auto failed = [path](std::string_view why) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("--cluster-token-file: {}: {}", path, why)));
  };
  const std::string name(path);
  // POSIX's open takes a file's mode as a variadic argument, only when it
  // creates the file, which O_RDONLY never does.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): see above.
  const FileDescriptor file(open(name.c_str(), O_RDONLY | O_CLOEXEC));
  if (file.get() < 0) {
    return failed(std::system_category().message(errno));
  }
  if (const auto why = WhyNotOwnersAlone(file.get()); why.has_value()) {
    return failed(*why);
  }
  // The longest token, a line break of two bytes, and one byte more, which
  // tells a file too long from one that fits.
  std::array<char, cluster::kMaxTokenBytes + 3> buffer{};
  const auto length = ReadInto(file.get(), buffer);
  if (!length.has_value()) {
    return failed(length.error());
  }
  auto token =
      cluster::ClusterToken::FromText(std::string_view(buffer.data(), *length));
  ext::sodium::Wipe(std::as_writable_bytes(std::span(buffer)));
  if (!token.has_value()) {
    return failed(token.error().message());
  }
  return std::move(*token);
}

// The cluster token of `command`, of `cluster` or none: of
// --cluster-token-file, of UMBRA_CLUSTER_TOKEN, or none. Fails as
// ParseClusterOptions.
std::expected<std::optional<cluster::ClusterToken>, Error> ParseToken(
    const cli::ParsedCommand& command,
    const std::optional<std::string_view>& cluster) {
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
  auto token = cluster::ClusterToken::FromText(variable);
  if (!token.has_value()) {
    return std::unexpected(OptionError(
        command,
        std::format("{}: {}", kClusterTokenVariable, token.error().message())));
  }
  return std::move(*token);
}

// Reads the --interface and --port of `command` into `options`, whose
// cluster is already read. Fails as ParseClusterOptions.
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
    const std::string_view name = command.Value("cluster");
    if (auto checked = discovery::CheckClusterName(name);
        !checked.has_value()) {
      return std::unexpected(OptionError(
          command, std::format("--cluster: {}", checked.error().message())));
    }
    options.cluster = name;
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
      end == ClusterEnd::kCoordinator
          ? "any machine that reaches this coordinator can join it as a "
            "render node"
          : "any machine on the network can pose as its coordinator";
  UMBRA_LOG_WARNING(kCluster,
                    "Cluster '{}' has no cluster token: {}; set {} or "
                    "--cluster-token-file on every machine of it, and keep "
                    "it on a private network or VPN",
                    *options.cluster, open, kClusterTokenVariable);
}

}  // namespace umbra::commands
