// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node serves one coordinator node after another, or one only, as
// the child of the fork of `umbra render`. apps/umbra/commands/join.h gives the
// steps.
//
// How a signal stops the render node. A signal interrupts a thread anywhere, so
// the function that handles it may touch nothing but a lock-free atomic or a
// volatile flag. But a run stops through a stop request, which may wake other
// threads. So there are two parts:
//
// 1. The handler of SIGINT and SIGTERM sets a flag, once each.
// 2. The search reads the flag, and ends. During a run, a thread that watches
//    the flag makes the stop request, and the render node leaves the run
//    cleanly.
//
// The handler resets as it runs. So a second signal, while the render node
// leaves, has its default action, and ends the process at once.
//
// The signals of the child. A terminal sends SIGINT and SIGTSTP to the child as
// well as to its coordinator node, and a scheduler may send SIGTERM to both.
// The child ignores all three. The coordinator node alone decides what the run
// does.
//
// The stderr of the child. The child may get a pipe to write through its
// coordinator node (apps/umbra/commands/join.h). It then does four things,
// before it writes anything:
//
// 1. Keep the terminal, as a copy of the stderr it inherits, for SIGQUIT's
//    thread stacks. The number of the copy is 10 or more. UMBRA_LOG names the
//    descriptors 2 to 9 (apps/umbra/log_output.h), so the copy takes no
//    destination of the log.
// 2. Make the pipe its stderr, with dup2(2). Every writer of stderr then takes
//    the pipe, a library's own included.
// 3. Have the stderr writer ask again what stderr is. The parent may have asked
//    before the fork, and found a terminal.
// 4. Ignore SIGPIPE. A write on a pipe with no reader raises it, and its
//    default action ends the process. Ignored, the write fails with EPIPE, and
//    the writers of stderr drop what they cannot write. So a child whose
//    coordinator node died goes on until its connection closes, and ends there.

#include "commands/join.h"

#include <fcntl.h>
// sigaction and its flags are POSIX's, which <csignal> does not declare.
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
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
#include <variant>
#include <vector>

#include "command_line.h"
#include "commands/command.h"
#include "device_listing.h"
#include "devices.h"
#include "node_stage.h"
#include "progress_output.h"
#include "stderr_output.h"
#include "thread_stacks.h"
#include "umbra/base/bridge/mdns/socket.h"
#include "umbra/base/core/build_info.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/version.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/device/gpu/module.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/network/discovery/cluster.h"
#include "umbra/network/discovery/finder.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/service/render_node.h"
#include "umbra/network/transport/tcp_transport.h"
#include "umbra/network/transport/token.h"
#include "umbra/network/transport/transport.h"

namespace umbra::commands {
namespace {

using base::core::Error;
using base::core::ErrorCode;

// Whether SIGINT or SIGTERM asks the render node to stop. The handler sets
// it. The search and the run's watcher read it, and the run is then left
// cleanly. A signal handler reaches nothing but a global. The watcher is
// another thread, and a volatile sig_atomic_t does not order it with the
// handler. A lock-free atomic is both async-signal-safe and safe across
// threads.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
std::atomic<bool> stop_requested{false};
static_assert(std::atomic<bool>::is_always_lock_free);

// The handler of SIGINT and SIGTERM, which asks the render node to stop.
void RequestStop(int /*signal*/) { stop_requested.store(true); }

// How often the watcher of a run looks for a stop request.
constexpr std::chrono::milliseconds kStopPoll{50};

// How long the render node of the fork waits for its parent's welcome. In
// effect, it waits as long as the parent lives. The parent greets the
// child only once the parent starts accepting, after it reads the stage's
// plan. A large stage makes that slower than kHandshakeTimeout. A parent
// that fails or ends first closes its listening socket. That resets the
// waiting connection, and ends the wait at once.
constexpr std::chrono::milliseconds kForkedWelcomeWait = std::chrono::hours(24);

// Has SIGINT and SIGTERM stop the render node, once each. A second
// signal, while the render node leaves a run, ends it at once, as the
// default action does. Without SA_RESTART, a signal interrupts the
// search's wait, which then sees the request. Fails with kUnavailable when
// the system refuses a handler.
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

// Has the child of the fork ignore SIGINT, SIGTSTP and SIGTERM. A
// terminal sends SIGINT and SIGTSTP to every process of its foreground
// group. A scheduler may send SIGTERM to the group. The child's
// coordinator node acts on them. Fails with kUnavailable when the system
// refuses.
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

// The lowest number of the descriptor that keeps the terminal, a copy of
// the stderr inherited. UMBRA_LOG names the descriptors below it.
constexpr int kLowestTerminalCopy = 10;

// Has the child of the fork write through its coordinator node, which
// relays `pipe`, the write end of a pipe. The pipe becomes stderr, and
// `pipe` itself is closed. The stderr inherited stays open under another
// number, for SIGQUIT's thread stacks. SIGPIPE is ignored from then on.
// Fails with kUnavailable when the system refuses a step. stderr is then
// the one inherited, and the copy is closed.
std::expected<void, Error> WriteThroughCoordinatorNode(int pipe) {
  const int terminal =
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): fcntl is variadic.
      fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, kLowestTerminalCopy);
  struct sigaction ignored{};
  ignored.sa_handler = SIG_IGN;
  sigemptyset(&ignored.sa_mask);
  if (terminal < 0 || sigaction(SIGPIPE, &ignored, nullptr) != 0 ||
      dup2(pipe, STDERR_FILENO) < 0) {
    Error refused(ErrorCode::kUnavailable,
                  std::format("cannot write through the coordinator node: {}",
                              std::system_category().message(errno)));
    if (terminal >= 0) {
      close(terminal);
    }
    return std::unexpected(std::move(refused));
  }
  close(pipe);
  diagnostics::ForgetStderr();
  WriteQuitStacksTo(terminal);
  return {};
}

// The devices of a render node, on the hardware it read. They are the
// devices that --devices asks for, all of one kind.
struct NodeDevices {
  // The machine's hardware.
  devices::Hardware hardware;
  // The devices chosen, at least one.
  std::vector<devices::RenderDevice> chosen;
};

// Reads the hardware, and resolves `choice` on it. It looks for GPUs only when
// `choice` is of GPUs. Fails as ResolveDevices does, with kInvalidArgument, a
// usage error. Fails as ReadHardwareFor does when the hardware cannot be read.
std::expected<NodeDevices, Error> ResolveNodeDevices(
    const devices::DeviceChoice& choice) {
  auto hardware = devices::ReadHardwareFor(choice.kind);
  if (!hardware.has_value()) {
    return std::unexpected(hardware.error());
  }
  auto chosen = devices::ResolveDevices(choice, *hardware);
  if (!chosen.has_value()) {
    return std::unexpected(chosen.error());
  }
  return NodeDevices{
      .hardware = *std::move(hardware),
      .chosen = *std::move(chosen),
  };
}

// Shows umbra's version and build, and the devices of `node`, on stderr,
// unless `global` has -q. Only `umbra join` calls it. `umbra render` shows
// the devices of its own render node itself.
void PrintDevices(const cli::ParsedCommand& global, const NodeDevices& node) {
  if (global.Count("quiet") > 0) {
    return;
  }
  const base::core::BuildInfo build = base::core::GetBuildInfo();
  std::print(stderr, "umbra version {} ({}, {})\n{}", base::core::Version(),
             build.build_type, build.arch,
             devices::FormatRenderDevices(node.hardware, node.chosen));
}

// The memory of `chosen`, a device of `hardware`, in bytes. It is the
// memory of the device's NUMA node or GPU, or 0 when unknown.
base::quantity::Bytes MemoryOf(const devices::Hardware& hardware,
                               const devices::RenderDevice& chosen) {
  if (const auto* const node =
          std::get_if<base::identity::NumaNode>(&chosen.id)) {
    const auto cpus =
        std::ranges::find(hardware.cpus, *node, &base::machine::CpuNode::node);
    return cpus == hardware.cpus.end() ? base::quantity::Bytes()
                                       : cpus->memory_bytes;
  }
  if (!hardware.gpus.has_value()) {
    return {};
  }
  const auto gpu = std::ranges::find(
      hardware.gpus->gpus, std::get<base::identity::CudaOrdinal>(chosen.id),
      &device::gpu::GpuDevice::ordinal);
  return gpu == hardware.gpus->gpus.end() ? base::quantity::Bytes()
                                          : gpu->memory_bytes;
}

// The render node that `node` is, as it joins from `origin`. It holds each
// device's name, kind and memory.
network::service::RenderNode RenderNodeOf(
    const NodeDevices& node, network::protocol::NodeOrigin origin) {
  network::service::RenderNode joined{.devices = {}, .origin = origin};
  for (const devices::RenderDevice& chosen : node.chosen) {
    joined.devices.push_back({
        .name = chosen.name,
        .kind = chosen.kind(),
        .memory_bytes = MemoryOf(node.hardware, chosen),
    });
  }
  return joined;
}

// Serves the run of the coordinator node of `link`, on the devices of
// `node`, as a render node that came from `origin`. ServeOneRun creates the
// devices for the run, and destroys them as it ends, which frees the run's
// render data and stage. It leaves the run cleanly once `leave` is requested.
// Returns how the run ended. Fails only when the devices cannot be created.
std::expected<network::service::RunEnd, Error> ServeOneRun(
    network::transport::Link& link, const NodeDevices& node,
    network::protocol::NodeOrigin origin, std::stop_token leave) {
  const auto created = devices::CreateDevices(node.chosen);
  if (!created.has_value()) {
    return std::unexpected(created.error());
  }
  const std::span<device::pipeline::Device* const> devices = created->devices;
  return network::service::ServeRun(
      link, RenderNodeOf(node, origin),
      [devices](std::string_view scene, std::string_view settings,
                contract::pass::ProductPasses& passes) {
        return OpenNodeStage(scene, settings, passes, devices);
      },
      network::protocol::SteadyClock(), std::move(leave));
}

// Turns SIGINT and SIGTERM into a request to leave the run. It watches
// from a thread of its own, while it lives.
class StopWatch {
 public:
  StopWatch()
      : watching_([this](const std::stop_token& stop) {
          base::thread::ConfigureThread("stop watch");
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

  // The token that asks the run to leave.
  [[nodiscard]] std::stop_token leave() const { return leave_.get_token(); }

 private:
  std::stop_source leave_;
  // The watching thread. It is declared last, so it stops before the
  // members it uses are destroyed.
  std::jthread watching_;
};

// Where a render node connects to `coordinator_node`. When the coordinator
// node's address is one of this machine's, the endpoint is the loopback, at the
// coordinator node's port. So a render node beside its coordinator node reaches
// it over the loopback, as the render node of the fork does. Otherwise the
// endpoint is the coordinator node's address.
network::transport::Endpoint EndpointOf(
    const network::discovery::CoordinatorNode& coordinator_node) {
  const network::transport::Endpoint& found = coordinator_node.endpoint;
  const bool own =
      base::bridge::mdns::IsOwnAddress(found.address).value_or(false);
  return {
      .address = own ? network::transport::kLoopback : found.address,
      .port = found.port,
  };
}

// Connects to `coordinator_node`, which `finder` found, from `host`, with
// `token`. Tells `finder` how it went, and says so on stderr. The connection
// is joined, failed, or refused because the coordinator node has another
// build or cluster token. `finder` then ignores a coordinator node that
// refused. Returns the Link, or none when the render node did not join.
std::optional<network::transport::Link> ConnectToCoordinatorNode(
    const network::discovery::CoordinatorNode& coordinator_node,
    const base::identity::HostName& host, network::discovery::Finder& finder,
    const std::optional<network::transport::ClusterToken>& token) {
  network::transport::TcpDialer dialer(host, token);
  auto link = dialer.Connect(EndpointOf(coordinator_node));
  if (!link.has_value()) {
    // A coordinator node of another build or cluster token refuses every try.
    // The render node warns once, and ignores it until it is replaced.
    if (link.error().code() == ErrorCode::kFailedPrecondition) {
      UMBRA_LOG_WARNING(kCluster, "Ignoring {}: {}",
                        network::discovery::Describe(coordinator_node),
                        link.error().message());
      finder.Refused();
      return std::nullopt;
    }
    UMBRA_LOG_WARNING(kCluster, "Cannot join {}: {}",
                      network::discovery::Describe(coordinator_node),
                      link.error().message());
    finder.Failed();
    return std::nullopt;
  }
  finder.Joined(coordinator_node);
  UMBRA_LOG_INFO(kCluster, "Joined {} as render node {}",
                 network::discovery::Describe(coordinator_node),
                 link->render_node);
  return std::move(*link);
}

// Joins `coordinator_node`, which `finder` found, with `token`. Then serves its
// run from `host`, on the devices of `node`. Tells `finder` how it went,
// and `finder` does not offer again a coordinator node that refused the render
// node, or whose run is for the other kind of device. Fails only when the
// devices cannot be created.
std::expected<void, Error> ServeCoordinatorNode(
    const network::discovery::CoordinatorNode& coordinator_node,
    const NodeDevices& node, const base::identity::HostName& host,
    network::discovery::Finder& finder,
    const std::optional<network::transport::ClusterToken>& token) {
  auto link = ConnectToCoordinatorNode(coordinator_node, host, finder, token);
  if (!link.has_value()) {
    return {};
  }
  const StopWatch watch;
  const auto ended = ServeOneRun(
      *link, node, network::protocol::NodeOrigin::kJoined, watch.leave());
  if (!ended.has_value()) {
    return std::unexpected(ended.error());
  }
  const std::string described = network::discovery::Describe(coordinator_node);
  switch (*ended) {
    case network::service::RunEnd::kRunEnded:
      UMBRA_LOG_INFO(kCluster, "The run of {} ended", described);
      break;
    case network::service::RunEnd::kRefused:
    // The render node has said why it takes no part. The next run of the
    // cluster is another coordinator node to `finder`, even on the same host.
    case network::service::RunEnd::kOtherKind:
      finder.Refused();
      return {};
    case network::service::RunEnd::kCoordinatorNodeLost:
      UMBRA_LOG_WARNING(kCluster, "Lost {} before its run ended", described);
      break;
    case network::service::RunEnd::kFailed:
      UMBRA_LOG_WARNING(kCluster, "Left the run of {}, unable to go on",
                        described);
      // The next run may fail in the same way, so the finder waits longer
      // before each new try.
      finder.Failed();
      return {};
    case network::service::RunEnd::kLeft:
      UMBRA_LOG_INFO(kCluster, "Left the run of {}", described);
      break;
  }
  finder.Left();
  return {};
}

// Searches with `finder` for each coordinator node in turn, until SIGINT or
// SIGTERM. Serves each coordinator node's run from `host`, on the devices of
// `node`, with `token`. Fails when the search fails, or the devices cannot
// be created.
std::expected<void, Error> ServeCoordinatorNodes(
    network::discovery::Finder& finder, const NodeDevices& node,
    const base::identity::HostName& host,
    const std::optional<network::transport::ClusterToken>& token) {
  while (!stop_requested.load()) {
    const auto found = finder.Next([] { return stop_requested.load(); });
    if (!found.has_value()) {
      return std::unexpected(found.error());
    }
    if (!found->has_value()) {
      return {};
    }
    if (auto served = ServeCoordinatorNode(**found, node, host, finder, token);
        !served.has_value()) {
      return served;
    }
  }
  return {};
}

// Opens the search for the coordinator node of `cluster`, on `interface` or on
// every interface with multicast. Also installs the handler of SIGINT and
// SIGTERM. Fails when no socket opens, or a handler is refused.
std::expected<network::discovery::Finder, Error> OpenFinder(
    const network::discovery::ClusterName& cluster,
    std::optional<std::string_view> interface) {
  auto sockets = base::bridge::mdns::OpenSockets(interface);
  if (!sockets.has_value()) {
    return std::unexpected(sockets.error());
  }
  auto finder =
      network::discovery::Finder::Create(std::move(*sockets), cluster);
  if (!finder.has_value()) {
    return std::unexpected(finder.error());
  }
  if (auto handled = HandleStopSignals(); !handled.has_value()) {
    return std::unexpected(handled.error());
  }
  return finder;
}

// Says on stderr why the render node of the fork did not join its
// coordinator node. `error` is the dialer's error. A coordinator node that is
// gone, or that closed the connection, says why itself, where the render
// node's lines show too. The render node's line is then for debugging alone.
// Otherwise the coordinator node did not answer in time, or refused the render
// node. The coordinator node then fails the run, since its render node is gone,
// and this warning says why.
void ReportNotJoined(const Error& error) {
  if (error.code() == ErrorCode::kPeerGone) {
    UMBRA_LOG_DEBUG(kCluster, "{}", error.message());
    return;
  }
  UMBRA_LOG_WARNING(kCluster, "{}", error.message());
}

// Starts the child of the fork as a render node, before it reads its
// devices. The child:
// 1. writes through its coordinator node, when given `relayed_stderr`
//    (WriteThroughCoordinatorNode). It does so first, so that everything it
//    writes takes the pipe;
// 2. ignores the terminal's signals;
// 3. hides its progress, which would only repeat its coordinator node's;
// 4. has oneTBB's pool threads set up, and initializes the libraries.
//
// Fails as each step does.
std::expected<void, Error> StartForkedRenderNode(
    std::optional<int> relayed_stderr) {
  if (relayed_stderr.has_value()) {
    if (auto relayed = WriteThroughCoordinatorNode(*relayed_stderr);
        !relayed.has_value()) {
      return relayed;
    }
  }
  if (auto ignored = IgnoreTerminalSignals(); !ignored.has_value()) {
    return ignored;
  }
  diagnostics::ConfigureProgress(diagnostics::ProgressDisplay::kHidden);
  base::thread::ConfigureThreadPoolWorkers();
  return InitializeLibraries();
}

// The options of `umbra join`: its cluster options, the cluster's name, which
// they must give, and its devices.
struct JoinOptions {
  // --cluster, --interface and the cluster token.
  ClusterOptions options;
  // The cluster's name, from --cluster.
  network::discovery::ClusterName cluster;
  // The devices to render on, from --devices. Never DevicePick::kNone.
  devices::DeviceChoice devices;
};

// Reads the --devices of `command`. Fails as ParseDevices does. Fails for none
// too, with or without a kind, since a render node renders on devices of its
// own.
std::expected<devices::DeviceChoice, Error> ParseNodeDevices(
    const cli::ParsedCommand& command) {
  const std::string_view spec = command.Value("devices");
  auto choice = devices::ParseDevices(spec);
  if (spec == "none" ||
      (choice.has_value() && choice->pick == devices::DevicePick::kNone)) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("join: --devices={} leaves the render node nothing to "
                    "render on: write --devices=all,cpu or --devices=all,gpu",
                    spec)));
  }
  return choice;
}

// Reads the options of `command`, the command line of `umbra join`, which
// must name a cluster. Fails as ParseClusterOptions and ParseNodeDevices do,
// and when --cluster is missing.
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
  auto devices = ParseNodeDevices(command);
  if (!devices.has_value()) {
    return std::unexpected(devices.error());
  }
  network::discovery::ClusterName cluster = *options->cluster;
  return JoinOptions{
      .options = std::move(*options),
      .cluster = std::move(cluster),
      .devices = *std::move(devices),
  };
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
  const auto node = ResolveNodeDevices(parsed->devices);
  if (!node.has_value()) {
    return Refused(node.error());
  }
  const auto host = network::discovery::HostLabel();
  if (!host.has_value()) {
    return Failure(host.error());
  }
  PrintDevices(global, *node);
  auto finder = OpenFinder(parsed->cluster, options.interface);
  if (!finder.has_value()) {
    return Failure(finder.error());
  }
  UMBRA_LOG_INFO(kCluster, "Looking for the coordinator node of cluster '{}'",
                 parsed->cluster);
  if (auto served = ServeCoordinatorNodes(*finder, *node, *host, options.token);
      !served.has_value()) {
    return Failure(served.error());
  }
  return kExitSuccess;
}

int ServeForkedRenderNode(
    const devices::DeviceChoice& devices,
    const network::transport::Endpoint& coordinator_node,
    const std::optional<network::transport::ClusterToken>& token,
    std::optional<int> relayed_stderr) {
  if (auto started = StartForkedRenderNode(relayed_stderr);
      !started.has_value()) {
    return Failure(started.error());
  }
  const auto node = ResolveNodeDevices(devices);
  if (!node.has_value()) {
    return Refused(node.error());
  }
  const auto host = network::discovery::HostLabel();
  if (!host.has_value()) {
    return Failure(host.error());
  }
  // The parent greets the child once the parent starts accepting, after it
  // reads the stage's plan. The child waits as long as the parent lives,
  // and a reset connection says the parent is gone.
  network::transport::TcpDialer dialer(*host, token, kForkedWelcomeWait);
  auto link = dialer.Connect(coordinator_node);
  if (!link.has_value()) {
    ReportNotJoined(link.error());
    return kExitFailure;
  }
  UMBRA_LOG_DEBUG(
      kCluster, "joined the coordinator node at {} as render node {}",
      network::transport::FormatEndpoint(coordinator_node), link->render_node);
  const auto ended =
      ServeOneRun(*link, *node, network::protocol::NodeOrigin::kForked, {});
  if (!ended.has_value()) {
    return Failure(ended.error());
  }
  return *ended == network::service::RunEnd::kRunEnded ? kExitSuccess
                                                       : kExitFailure;
}

}  // namespace umbra::commands
