// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra worker` serves one coordinator after another. See
// apps/umbra/commands/worker.h for its steps.
//
// SIGINT and SIGTERM set a flag, once each, which the search and the
// service of a run read: the search ends, and the service leaves its run
// cleanly. The handler is reset as it runs, so that a second signal, while
// the worker leaves, ends it at once, as the default action does.

#include "commands/worker.h"

// sigaction and its flags are POSIX's, which <csignal> does not declare.
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <signal.h>

#include <cerrno>
#include <csignal>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "command_line.h"
#include "commands/command.h"
#include "devices.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/tcp_transport.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/discovery/cluster.h"
#include "umbra/discovery/finder.h"
#include "umbra/ext/mdns/socket.h"
#include "umbra/remote/worker.h"

namespace umbra::commands {
namespace {

using core::Error;
using core::ErrorCode;

// Set by SIGINT and SIGTERM, which stop a worker; read by its search and
// by its service of a run, which then leaves the run cleanly. A signal
// handler reaches nothing but a global.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
volatile std::sig_atomic_t stop_requested = 0;

// The handler of SIGINT and SIGTERM: asks the worker to stop.
extern "C" void RequestStop(int /*signal*/) { stop_requested = 1; }

// Has SIGINT and SIGTERM stop the worker, once each: a second one, while
// it leaves a run, ends it at once, as the default action does. Without
// SA_RESTART, a signal interrupts the search's wait, which then sees the
// request. Fails with kUnavailable when the system refuses a handler.
std::expected<void, Error> HandleStopSignals() {
  struct sigaction action{};
  action.sa_handler = RequestStop;
  sigemptyset(&action.sa_mask);
  action.sa_flags = static_cast<int>(SA_RESETHAND);
  if (sigaction(SIGINT, &action, nullptr) != 0 ||
      sigaction(SIGTERM, &action, nullptr) != 0) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot handle SIGINT and SIGTERM: {}",
                          std::system_category().message(errno))));
  }
  return {};
}

// The search for the coordinator of `cluster` on `interface`, or on every
// interface with multicast, with SIGINT and SIGTERM handled. Fails when no
// socket opens or a handler is refused.
std::expected<discovery::Finder, Error> OpenFinder(
    std::string_view cluster, std::optional<std::string_view> interface) {
  auto sockets = ext::mdns::OpenSockets(interface);
  if (!sockets.has_value()) {
    return std::unexpected(sockets.error());
  }
  auto finder = discovery::Finder::Create(std::move(*sockets), cluster,
                                          umbra::cluster::kProtocolVersion);
  if (!finder.has_value()) {
    return std::unexpected(finder.error());
  }
  if (auto handled = HandleStopSignals(); !handled.has_value()) {
    return std::unexpected(handled.error());
  }
  return finder;
}

// Connects to `coordinator`, which `finder` found, and tells `finder` how
// it went: joined, failed, or refused as of another build, which `finder`
// then ignores. Says so on stderr. Gives the Link; none when the worker did
// not join.
std::optional<cluster::Link> Join(const discovery::Coordinator& coordinator,
                                  discovery::Finder& finder) {
  cluster::TcpDialer dialer;
  auto link = dialer.Connect(
      {.address = coordinator.address.octets, .port = coordinator.port});
  if (!link.has_value()) {
    // A coordinator of another build refuses every try: it is ignored, and
    // warned about once, until it is replaced.
    if (link.error().code() == ErrorCode::kFailedPrecondition) {
      UMBRA_LOG_WARNING(kCluster, "Ignoring {}: {}",
                        discovery::Describe(coordinator),
                        link.error().message());
      finder.Refused();
      return std::nullopt;
    }
    UMBRA_LOG_WARNING(kCluster, "Cannot join {}: {}",
                      discovery::Describe(coordinator), link.error().message());
    finder.Failed();
    return std::nullopt;
  }
  finder.Joined(coordinator);
  UMBRA_LOG_INFO(kCluster, "Joined {} as worker {}",
                 discovery::Describe(coordinator), link->session);
  return std::move(*link);
}

// Joins `coordinator`, which `finder` found, and serves its run on the
// devices of `chosen`, created for it, from `host`: destroying them as the
// run ends frees their render data. Tells `finder` how it went. Fails only
// when the devices cannot be created.
std::expected<void, Error> ServeCoordinator(
    const discovery::Coordinator& coordinator,
    std::span<const devices::RenderDevice> chosen, std::string_view host,
    discovery::Finder& finder) {
  auto link = Join(coordinator, finder);
  if (!link.has_value()) {
    return {};
  }
  {
    const auto created = devices::CreateDevices(chosen);
    if (!created.has_value()) {
      return std::unexpected(created.error());
    }
    switch (remote::Serve(*link, created->devices, host,
                          [] { return stop_requested != 0; })) {
      case remote::ServiceEnd::kRunEnded:
        UMBRA_LOG_INFO(kCluster, "The run of {} ended",
                       discovery::Describe(coordinator));
        break;
      case remote::ServiceEnd::kCoordinatorLost:
        UMBRA_LOG_WARNING(kCluster, "Lost {} before its run ended",
                          discovery::Describe(coordinator));
        break;
      case remote::ServiceEnd::kLeft:
        UMBRA_LOG_INFO(kCluster, "Left the run of {}",
                       discovery::Describe(coordinator));
        break;
    }
  }
  finder.Left();
  return {};
}

// The devices `worker`'s --devices names, all by default. Fails with a
// usage error, kInvalidArgument, for a name that is no device, or for
// none: a worker renders on devices of its own.
std::expected<std::vector<devices::RenderDevice>, Error> WorkerDevices(
    const cli::ParsedCommand& worker) {
  const auto hardware = devices::ReadHardware();
  if (!hardware.has_value()) {
    return std::unexpected(hardware.error());
  }
  auto chosen = devices::ResolveDevices(worker.Value("devices"),
                                        devices::RenderDevices(*hardware));
  if (chosen.has_value() && chosen->empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              "worker: --devices=none leaves the worker nothing to render on"));
  }
  return chosen;
}

// Searches with `finder` for each coordinator in turn, and serves its run
// on the devices of `chosen`, from `host`, until SIGINT or SIGTERM. Fails
// when the search fails or the devices cannot be created.
std::expected<void, Error> ServeCoordinators(
    discovery::Finder& finder, std::span<const devices::RenderDevice> chosen,
    std::string_view host) {
  while (stop_requested == 0) {
    const auto found = finder.Next([] { return stop_requested != 0; });
    if (!found.has_value()) {
      return std::unexpected(found.error());
    }
    if (!found->has_value()) {
      return {};
    }
    if (auto served = ServeCoordinator(**found, chosen, host, finder);
        !served.has_value()) {
      return served;
    }
  }
  return {};
}

}  // namespace

int Worker(const cli::ParsedCommand& worker) {
  const auto options = ParseClusterOptions(worker);
  if (!options.has_value()) {
    return UsageError(options.error());
  }
  if (!options->cluster.has_value()) {
    return UsageError(Error(ErrorCode::kInvalidArgument,
                            "worker: missing --cluster=<name>; see 'umbra "
                            "worker -h'"));
  }
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  const auto chosen = WorkerDevices(worker);
  if (!chosen.has_value()) {
    return Refused(chosen.error());
  }
  const auto host = discovery::HostLabel();
  if (!host.has_value()) {
    return Failure(host.error());
  }
  auto finder = OpenFinder(*options->cluster, options->interface);
  if (!finder.has_value()) {
    return Failure(finder.error());
  }
  UMBRA_LOG_INFO(kCluster, "Looking for the coordinator of cluster '{}'",
                 *options->cluster);
  if (auto served = ServeCoordinators(*finder, *chosen, *host);
      !served.has_value()) {
    return Failure(served.error());
  }
  return kExitSuccess;
}

}  // namespace umbra::commands
