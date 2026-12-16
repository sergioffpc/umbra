// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node serves one coordinator after another, or, as the
// child of `umbra render`'s fork, the one. See
// apps/umbra/commands/join.h for its steps.
//
// SIGINT and SIGTERM set a flag, once each, which the search reads, and which a
// watcher turns into the run's stop request: the search ends, and the run is
// left cleanly. A signal handler may touch nothing but a lock-free atomic or a
// volatile flag, so the request itself, which may wake threads, is made from
// the watcher's thread. The handler is reset as it runs, so that a second
// signal, while the render node leaves, ends it at once, as the default action
// does. The child of the fork ignores SIGINT and SIGTSTP, which a terminal
// sends, and SIGTERM, which a scheduler may: they reach its coordinator, in the
// same process group, which alone decides what the run does.

#include "commands/join.h"

// sigaction and its flags are POSIX's, which <csignal> does not declare.
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <signal.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <print>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "command_line.h"
#include "commands/command.h"
#include "device_listing.h"
#include "devices.h"
#include "node_stage.h"
#include "progress_output.h"
#include "umbra/cluster/tcp_transport.h"
#include "umbra/cluster/token.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/build_info.h"
#include "umbra/core/cpu_topology.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/thread_setup.h"
#include "umbra/core/version.h"
#include "umbra/device/device.h"
#include "umbra/device/gpu/module.h"
#include "umbra/device/product_passes.h"
#include "umbra/discovery/cluster.h"
#include "umbra/discovery/finder.h"
#include "umbra/ext/mdns/socket.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/render_node.h"

namespace umbra::commands {
namespace {

using core::Error;
using core::ErrorCode;

// Set by SIGINT and SIGTERM, which stop a render node; read by its search
// and by the watcher of its run, which then leaves the run cleanly. A
// signal handler reaches nothing but a global. The watcher is another
// thread, which a volatile sig_atomic_t does not order with the handler: a
// lock-free atomic is both async-signal-safe and safe across threads.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
std::atomic<bool> stop_requested{false};
static_assert(std::atomic<bool>::is_always_lock_free);

// The handler of SIGINT and SIGTERM: asks the render node to stop.
void RequestStop(int /*signal*/) { stop_requested.store(true); }

// How often the watcher of a run looks for a stop request.
constexpr std::chrono::milliseconds kStopPoll{50};

// How long the render node of `umbra render`'s fork waits for its parent's
// welcome: as long as the parent lives, in effect. The parent greets it
// only once it starts accepting, after reading the stage's plan, which a
// large stage makes slower than kHandshakeTimeout; a parent that fails or
// ends first closes its listening socket, which resets the connection
// waiting there and ends the wait at once.
constexpr std::chrono::milliseconds kForkedWelcomeWait = std::chrono::hours(24);

// Has SIGINT and SIGTERM stop the render node, once each: a second one,
// while it leaves a run, ends it at once, as the default action does.
// Without SA_RESTART, a signal interrupts the search's wait, which then
// sees the request. Fails with kUnavailable when the system refuses a
// handler.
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

// Has the child of the fork ignore SIGINT and SIGTSTP, which a terminal
// sends to every process of its foreground group, and SIGTERM, which a
// scheduler may send to the group: its coordinator acts on them. Fails
// with kUnavailable when the system refuses.
std::expected<void, Error> IgnoreTerminalSignals() {
  struct sigaction action{};
  action.sa_handler = SIG_IGN;
  sigemptyset(&action.sa_mask);
  for (const int signal : {SIGINT, SIGTERM, SIGTSTP}) {
    if (sigaction(signal, &action, nullptr) != 0) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable,
                std::format("cannot ignore SIGINT, SIGTERM and SIGTSTP: {}",
                            std::system_category().message(errno))));
    }
  }
  return {};
}

// The devices of a render node: those --devices names, every one a
// render may use by default, on
// the hardware it read.
struct NodeDevices {
  // The machine's hardware.
  devices::Hardware hardware;
  // The devices chosen, at least one.
  std::vector<devices::RenderDevice> chosen;
};

// Reads the hardware and resolves `spec`, --devices's value, on it. Fails
// with kInvalidArgument, a usage error, for a name that is no device, or
// for none: a render node renders on devices of its own.
std::expected<NodeDevices, Error> ResolveNodeDevices(std::string_view spec) {
  auto hardware = devices::ReadHardware();
  if (!hardware.has_value()) {
    return std::unexpected(hardware.error());
  }
  auto chosen =
      devices::ResolveDevices(spec, devices::RenderDevices(*hardware));
  if (!chosen.has_value()) {
    return std::unexpected(chosen.error());
  }
  if (chosen->empty()) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 "join: --devices=none leaves the "
                                 "render node nothing to render on"));
  }
  return NodeDevices{
      .hardware = *std::move(hardware),
      .chosen = *std::move(chosen),
  };
}

// Shows umbra's version and build and the devices of `node` on stderr,
// unless `global` has -q: `umbra join`'s, since `umbra render` shows
// those of its own render node itself.
void PrintDevices(const cli::ParsedCommand& global, const NodeDevices& node) {
  if (global.Count("quiet") > 0) {
    return;
  }
  const core::BuildInfo build = core::GetBuildInfo();
  std::print(stderr, "umbra version {} ({}, {})\n{}", core::Version(),
             build.build_type, build.arch,
             devices::FormatRenderDevices(node.hardware, node.chosen));
}

// The memory of `chosen`, a device of `hardware`, in bytes: its NUMA
// node's or its GPU's; 0 when unknown.
std::uint64_t MemoryOf(const devices::Hardware& hardware,
                       const devices::RenderDevice& chosen) {
  if (chosen.kind == devices::DeviceKind::kCpu) {
    const auto cpus =
        std::ranges::find(hardware.cpus, chosen.index, &core::CpuNode::node);
    return cpus == hardware.cpus.end() ? 0 : cpus->memory_bytes;
  }
  if (!hardware.gpus.has_value()) {
    return 0;
  }
  const auto gpu = std::ranges::find(hardware.gpus->gpus, chosen.index,
                                     &device::gpu::GpuDevice::ordinal);
  return gpu == hardware.gpus->gpus.end() ? 0 : gpu->memory_bytes;
}

// The render node `node` is, from `host`, as it joins: each device's name,
// kind and memory.
remote::RenderNode RenderNodeOf(const NodeDevices& node, std::string host) {
  remote::RenderNode joined{.host = std::move(host), .devices = {}};
  for (const devices::RenderDevice& chosen : node.chosen) {
    joined.devices.push_back({
        .name = chosen.name,
        .kind = chosen.kind == devices::DeviceKind::kCpu
                    ? device::DeviceKind::kCpu
                    : device::DeviceKind::kGpu,
        .memory_bytes = MemoryOf(node.hardware, chosen),
    });
  }
  return joined;
}

// Serves the run of the coordinator of `link`, on the devices of `node`,
// created for it and destroyed as it ends, which frees its render data
// and its stage, from `host`; leaves it cleanly once `leave` is requested.
// Gives how it ended; fails only when the devices cannot be created.
std::expected<remote::RunEnd, Error> ServeOneRun(cluster::Link& link,
                                                 const NodeDevices& node,
                                                 const std::string& host,
                                                 std::stop_token leave) {
  const auto created = devices::CreateDevices(node.chosen);
  if (!created.has_value()) {
    return std::unexpected(created.error());
  }
  const std::span<device::Device* const> devices = created->devices;
  return remote::ServeRun(
      link, RenderNodeOf(node, host),
      [devices](std::string_view scene, std::string_view settings,
                device::ProductPasses& passes) {
        return OpenNodeStage(scene, settings, passes, devices);
      },
      remote::SteadyClock(), std::move(leave));
}

// Turns SIGINT and SIGTERM into a request to leave the run, from a thread
// of its own, while it lives.
class StopWatch {
 public:
  StopWatch()
      : watching_([this](const std::stop_token& stop) {
          while (!stop.stop_requested()) {
            if (stop_requested.load()) {
              leave_.request_stop();
              return;
            }
            std::this_thread::sleep_for(kStopPoll);
          }
        }) {}
  StopWatch(const StopWatch&) = delete;
  StopWatch& operator=(const StopWatch&) = delete;
  StopWatch(StopWatch&&) = delete;
  StopWatch& operator=(StopWatch&&) = delete;
  ~StopWatch() = default;

  // What the run leaves on.
  [[nodiscard]] std::stop_token leave() const { return leave_.get_token(); }

 private:
  std::stop_source leave_;
  // Declared last, so that it stops before what it uses goes.
  std::jthread watching_;
};

// Where a render node connects to `coordinator`: the loopback, at its
// port, when its address is one of this machine's, so that a render node
// beside its coordinator reaches it over the loopback, as the render node
// of `umbra render`'s fork does; its address otherwise.
cluster::Endpoint EndpointOf(const discovery::Coordinator& coordinator) {
  const bool own = ext::mdns::IsOwnAddress(coordinator.address).value_or(false);
  return {
      .address = own ? cluster::kLoopback : coordinator.address.octets,
      .port = coordinator.port,
  };
}

// Connects to `coordinator`, which `finder` found, holding `token`, and
// tells `finder` how it went: joined, failed, or refused as of another
// build or cluster token, which `finder` then ignores. Says so on stderr.
// Gives the Link; none when the render node did not join.
std::optional<cluster::Link> ConnectToCoordinator(
    const discovery::Coordinator& coordinator, discovery::Finder& finder,
    const std::optional<cluster::ClusterToken>& token) {
  cluster::TcpDialer dialer(token);
  auto link = dialer.Connect(EndpointOf(coordinator));
  if (!link.has_value()) {
    // A coordinator of another build, or of another cluster token, refuses
    // every try: it is ignored, and warned about once, until it is
    // replaced.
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
  UMBRA_LOG_INFO(kCluster, "Joined {} as render node {}",
                 discovery::Describe(coordinator), link->session);
  return std::move(*link);
}

// Joins `coordinator`, which `finder` found, holding `token`, and serves
// its run on the devices of `node`, from `host`. Tells `finder` how it
// went: a coordinator that refused the render node is not offered again.
// Fails only when the devices cannot be created.
std::expected<void, Error> ServeCoordinator(
    const discovery::Coordinator& coordinator, const NodeDevices& node,
    const std::string& host, discovery::Finder& finder,
    const std::optional<cluster::ClusterToken>& token) {
  auto link = ConnectToCoordinator(coordinator, finder, token);
  if (!link.has_value()) {
    return {};
  }
  const StopWatch watch;
  const auto ended = ServeOneRun(*link, node, host, watch.leave());
  if (!ended.has_value()) {
    return std::unexpected(ended.error());
  }
  const std::string described = discovery::Describe(coordinator);
  switch (*ended) {
    case remote::RunEnd::kRunEnded:
      UMBRA_LOG_INFO(kCluster, "The run of {} ended", described);
      break;
    case remote::RunEnd::kRefused:
      finder.Refused();
      return {};
    case remote::RunEnd::kCoordinatorLost:
      UMBRA_LOG_WARNING(kCluster, "Lost {} before its run ended", described);
      break;
    case remote::RunEnd::kFailed:
      UMBRA_LOG_WARNING(kCluster, "Left the run of {}, unable to go on",
                        described);
      break;
    case remote::RunEnd::kLeft:
      UMBRA_LOG_INFO(kCluster, "Left the run of {}", described);
      break;
  }
  finder.Left();
  return {};
}

// Searches with `finder` for each coordinator in turn, and serves its run
// on the devices of `node`, from `host`, holding `token`, until SIGINT or
// SIGTERM. Fails when the search fails or the devices cannot be created.
std::expected<void, Error> ServeCoordinators(
    discovery::Finder& finder, const NodeDevices& node, const std::string& host,
    const std::optional<cluster::ClusterToken>& token) {
  while (!stop_requested.load()) {
    const auto found = finder.Next([] { return stop_requested.load(); });
    if (!found.has_value()) {
      return std::unexpected(found.error());
    }
    if (!found->has_value()) {
      return {};
    }
    if (auto served = ServeCoordinator(**found, node, host, finder, token);
        !served.has_value()) {
      return served;
    }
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
  auto finder = discovery::Finder::Create(std::move(*sockets), cluster);
  if (!finder.has_value()) {
    return std::unexpected(finder.error());
  }
  if (auto handled = HandleStopSignals(); !handled.has_value()) {
    return std::unexpected(handled.error());
  }
  return finder;
}

// Says on stderr why the render node of `umbra render`'s fork did not join its
// coordinator, for `error`, the dialer's. A coordinator that is gone, or that
// closed the connection, says why itself, on the same stderr: the render node's
// line is then for debugging alone. Otherwise the coordinator did not answer in
// time or refused the render node, and fails the run as its render node gone:
// this warning says why.
void ReportNotJoined(const Error& error) {
  if (error.code() == ErrorCode::kPeerGone) {
    UMBRA_LOG_DEBUG(kCluster, "{}", error.message());
    return;
  }
  UMBRA_LOG_WARNING(kCluster, "{}", error.message());
}

// The options of `umbra join`: its cluster options, and the name of
// the cluster they must give.
struct JoinOptions {
  // --cluster, --interface and the cluster token.
  ClusterOptions options;
  // The cluster's name, of --cluster. Viewing argv.
  std::string_view cluster;
};

// The options of `command`, `umbra join`, which must name a cluster. Fails as
// ParseClusterOptions, and when --cluster is missing.
std::expected<JoinOptions, Error> ParseJoinOptions(
    const cli::ParsedCommand& command) {
  auto options = ParseClusterOptions(command);
  if (!options.has_value()) {
    return std::unexpected(options.error());
  }
  if (!options->cluster.has_value()) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 "join: missing --cluster=<name>; see "
                                 "'umbra join -h'"));
  }
  const std::string_view cluster = *options->cluster;
  return JoinOptions{.options = std::move(*options), .cluster = cluster};
}

}  // namespace

int Join(const cli::ParsedCommand& global, const cli::ParsedCommand& command) {
  const auto parsed = ParseJoinOptions(command);
  if (!parsed.has_value()) {
    return UsageError(parsed.error());
  }
  const ClusterOptions& options = parsed->options;
  WarnOpenCluster(options, ClusterEnd::kRenderNode);
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  const auto node = ResolveNodeDevices(command.Value("devices"));
  if (!node.has_value()) {
    return Refused(node.error());
  }
  const auto host = discovery::HostLabel();
  if (!host.has_value()) {
    return Failure(host.error());
  }
  PrintDevices(global, *node);
  devices::WarnDevicesLeftOut(command.Value("devices"),
                              devices::RenderDevices(node->hardware));
  auto finder = OpenFinder(parsed->cluster, options.interface);
  if (!finder.has_value()) {
    return Failure(finder.error());
  }
  UMBRA_LOG_INFO(kCluster, "Looking for the coordinator of cluster '{}'",
                 parsed->cluster);
  if (auto served = ServeCoordinators(*finder, *node, *host, options.token);
      !served.has_value()) {
    return Failure(served.error());
  }
  return kExitSuccess;
}

int ServeForkedRenderNode(std::string_view devices,
                          const cluster::Endpoint& coordinator,
                          const std::optional<cluster::ClusterToken>& token) {
  if (auto ignored = IgnoreTerminalSignals(); !ignored.has_value()) {
    return Failure(ignored.error());
  }
  // Its coordinator shows the run's progress, on the same terminal: the
  // render node's own lines would only repeat it.
  diagnostics::ConfigureProgress(diagnostics::ProgressDisplay::kHidden);
  core::NameThreadPoolWorkers();
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  const auto node = ResolveNodeDevices(devices);
  if (!node.has_value()) {
    return Refused(node.error());
  }
  const auto host = discovery::HostLabel();
  if (!host.has_value()) {
    return Failure(host.error());
  }
  // Its parent greets it once it starts accepting, which it may do only
  // after opening the stage: the welcome is waited for as long as the
  // parent lives, which a reset connection says.
  cluster::TcpDialer dialer(token, kForkedWelcomeWait);
  auto link = dialer.Connect(coordinator);
  if (!link.has_value()) {
    ReportNotJoined(link.error());
    return kExitFailure;
  }
  UMBRA_LOG_DEBUG(kCluster, "joined the coordinator at {} as render node {}",
                  cluster::FormatEndpoint(coordinator), link->session);
  const auto ended = ServeOneRun(*link, *node, *host, {});
  if (!ended.has_value()) {
    return Failure(ended.error());
  }
  return *ended == remote::RunEnd::kRunEnded ? kExitSuccess : kExitFailure;
}

}  // namespace umbra::commands
