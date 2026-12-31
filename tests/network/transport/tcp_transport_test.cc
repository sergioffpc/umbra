// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the handshake over TCP
// (include/umbra/network/transport/tcp_transport.h), and what a connection's
// socket holds once a send stalls.
// include/umbra/network/transport/transport.h owns the handshake. The tests run
// on the loopback, at a port that the system picks. So tests that run at once
// never collide.
//
// Over TCP, the two ends run in two threads, as on two machines. The
// coordinator node's Accept runs in the test's thread. The render node's
// Connect runs in another thread.
//
// A coordinator node listens to whatever connects. So it must also refuse, and
// promptly, a peer that is not an umbra of its build. Such a peer closes
// before or within its hello. Or it sends bytes that are no message frame
// at all, as a port scanner or a misdirected HTTP client does. A render node
// must refuse a coordinator node's address that answers with such bytes too.
// The test plays those peers with raw sockets of its own.
//
// Each step waits at most kStep, which is longer than the handshake's own
// timeout, kHandshakeTimeout. So a step that hangs fails the test, rather
// than blocking the suite.

#include "umbra/network/transport/tcp_transport.h"

#include <gtest/gtest.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <future>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "diagnostics_capture.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/token.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::transport {
namespace {

using base::core::Build;
using base::core::ThisBuild;
using base::identity::HostName;
using base::identity::Ipv4Address;
using base::identity::Port;

using base::core::Error;
using base::core::ErrorCode;
using Clock = std::chrono::steady_clock;

// The longest wait of a step of a test. It is longer than kHandshakeTimeout,
// which bounds every wait of a handshake that goes wrong.
constexpr std::chrono::milliseconds kStep = 2 * kHandshakeTimeout;

// How long one Accept waits while a test watches a render node's Connect.
constexpr std::chrono::milliseconds kPoll{20};

// Gives a build other than this umbra's, with the same version and another
// commit. A machine left on an earlier commit of a branch runs such a build.
Build OtherCommit() {
  return {.version = ThisBuild().version,
          .commit = "0123456789abcdef0123456789abcdef01234567"};
}

// The first bytes that a web client sends. Read as a message frame's header,
// the first twelve bytes give a length of about 6 exabytes. They also give a
// kind that names no message.
constexpr std::string_view kGarbage = "GET / HTTP/1.1\r\nHost: umbra\r\n\r\n";

// Whether `text` names both the version and the commit of `build`.
bool NamesBuild(std::string_view text, const Build& build) {
  return text.contains(build.version) && text.contains(build.commit);
}

// A raw socket is a TCP socket of the test's own, closed when destroyed.
class RawSocket {
 public:
  // Takes over the descriptor `socket`. The value -1 means no socket.
  explicit RawSocket(int socket) : socket_(socket) {}
  RawSocket(const RawSocket&) = delete;
  RawSocket& operator=(const RawSocket&) = delete;
  // Takes over the socket of `other`, and leaves `other` with none.
  RawSocket(RawSocket&& other) noexcept
      : socket_(std::exchange(other.socket_, -1)) {}
  RawSocket& operator=(RawSocket&&) = delete;
  // Closes the socket, if any.
  ~RawSocket() { Close(); }

  // Gives the descriptor, or -1 once the socket is closed.
  [[nodiscard]] int get() const { return socket_; }
  // Closes the socket now. The peer then reads the end of the stream.
  void Close() {
    if (socket_ >= 0) {
      close(socket_);
      socket_ = -1;
    }
  }
  // Writes `bytes` in one blocking send. Says whether the send wrote them
  // all.
  [[nodiscard]] bool HasWritten(std::string_view bytes) const {
    return std::cmp_equal(
        send(socket_, bytes.data(), bytes.size(), MSG_NOSIGNAL), bytes.size());
  }

 private:
  // The descriptor.
  int socket_;
};

// Gives the loopback address at `port`, for the socket calls.
sockaddr_in LoopbackAddress(Port port) {
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(std::to_underlying(port));
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  return address;
}

// Gives a blocking socket connected to the loopback at `port`. It gives no
// socket on a failure.
RawSocket ConnectRaw(Port port) {
  RawSocket socket(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  const sockaddr_in address = LoopbackAddress(port);
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): POSIX API.
  const bool is_connected =
      socket.get() >= 0 &&
      connect(socket.get(), reinterpret_cast<const sockaddr*>(&address),
              sizeof(address)) == 0;
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  if (!is_connected) {
    socket.Close();
  }
  return socket;
}

// Gives a socket that listens on the loopback, and the port that the system
// picks for it. The socket plays a coordinator node that is not umbra.
std::pair<RawSocket, Port> ListenRaw() {
  RawSocket socket(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  sockaddr_in address = LoopbackAddress(kAnyPort);
  socklen_t length = sizeof(address);
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): POSIX API.
  const bool is_listening =
      socket.get() >= 0 &&
      bind(socket.get(), reinterpret_cast<const sockaddr*>(&address),
           sizeof(address)) == 0 &&
      listen(socket.get(), 1) == 0 &&
      getsockname(socket.get(), reinterpret_cast<sockaddr*>(&address),
                  &length) == 0;
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  if (!is_listening) {
    socket.Close();
  }
  return {std::move(socket), Port{ntohs(address.sin_port)}};
}

// Gives the next connection to `listening`, after a wait of at most kStep.
// It gives no socket when no connection came.
RawSocket AcceptRaw(const RawSocket& listening) {
  pollfd ready{.fd = listening.get(), .events = POLLIN, .revents = 0};
  if (poll(&ready, 1, static_cast<int>(kStep.count())) != 1) {
    return RawSocket(-1);
  }
  return RawSocket(accept4(listening.get(), nullptr, nullptr, SOCK_CLOEXEC));
}

// Reads what arrives on `socket` within kStep. So a later close sends no
// reset, which could drop what the socket wrote.
void Drain(const RawSocket& socket) {
  pollfd ready{.fd = socket.get(), .events = POLLIN, .revents = 0};
  std::array<char, 256> bytes{};
  if (poll(&ready, 1, static_cast<int>(kStep.count())) == 1) {
    recv(socket.get(), bytes.data(), bytes.size(), MSG_DONTWAIT);
  }
}

// Opens a listener of `build` on the loopback, at a port that the system
// picks.
std::unique_ptr<TcpListener> OpenListener(Build build = ThisBuild()) {
  auto listener = TcpListener::Open({.address = kLoopback, .port = kAnyPort},
                                    std::nullopt, std::move(build));
  EXPECT_TRUE(listener.has_value()) << listener.error().message();
  return listener.has_value() ? std::move(*listener) : nullptr;
}

// The host that the tests' render nodes name in their hellos.
HostName Host() { return HostName("render-01"); }

// Connects a render node of `build`, on Host, to the loopback at `port`, in
// a thread of its own. The render node holds `token`, or none. The future
// gives the render node's Link or its error.
std::future<std::expected<Link, Error>> Dial(
    Port port, Build build = ThisBuild(),
    std::optional<ClusterToken> token = std::nullopt) {
  return std::async(std::launch::async, [port, build = std::move(build),
                                         token = std::move(token)] {
    TcpDialer dialer(Host(), token, kHandshakeTimeout, build);
    return dialer.Connect({.address = kLoopback, .port = port});
  });
}

// Gives the token of `text`. The text must be a valid token.
ClusterToken TokenOf(std::string_view text) {
  auto token = ClusterToken::FromText(text);
  EXPECT_TRUE(token.has_value()) << token.error().message();
  return std::move(*token);
}

// Whether `future` is ready within kStep.
template <typename T>
bool IsReadyInTime(const std::future<T>& future) {
  return future.wait_for(kStep) == std::future_status::ready;
}

// Accepts on `listener` until `render_node` finishes connecting, or until
// kStep passes. Says whether the listener gave a Link meanwhile.
bool HasAcceptedWhile(
    TcpListener& listener,
    const std::future<std::expected<Link, Error>>& render_node) {
  const Clock::time_point deadline = Clock::now() + kStep;
  bool has_accepted = false;
  while (Clock::now() < deadline && render_node.wait_for(std::chrono::seconds(
                                        0)) != std::future_status::ready) {
    const auto accepted = listener.Accept(kPoll);
    has_accepted =
        has_accepted || (accepted.has_value() && accepted->has_value());
  }
  return has_accepted;
}

// Sends a message of `kind` from `sender`. Checks that `receiver` receives
// the message whole within kStep.
void ExpectCarried(Connection& sender, Connection& receiver, MessageKind kind) {
  const std::array<std::byte, 5> payload = {
      std::byte{0x00}, std::byte{0x7f}, std::byte{0x80},
      std::byte{0xff}, std::byte{0x2a},
  };
  ASSERT_TRUE(sender.Send(kind, payload).has_value());
  const auto received = receiver.Receive(kStep);
  ASSERT_TRUE(received.has_value()) << received.error().message();
  ASSERT_EQ(received->status, ReceiveStatus::kMessage);
  EXPECT_EQ(received->kind, kind);
  EXPECT_TRUE(std::ranges::equal(received->payload, payload));
}

// Checks that `listener` accepts a render node of its build after it refused
// the peers before. The refusals neither stop nor hang the listener.
void ExpectAcceptsARenderNode(TcpListener& listener) {
  auto render_node = Dial(listener.port());
  const auto accepted = listener.Accept(kStep);
  ASSERT_TRUE(IsReadyInTime(render_node));
  const auto link = render_node.get();
  ASSERT_TRUE(link.has_value()) << link.error().message();
  if (!accepted.has_value() || !accepted->has_value()) {
    FAIL() << "the render node's connections were not accepted";
  }
  EXPECT_EQ((*accepted)->render_node, link->render_node);
}

// A listener accepts a render node of its own build over TCP. Both ends hold
// a Link of the first render node id, and of the host the hello named. The
// render node's peer is the coordinator node's endpoint. The socket carries
// messages both ways.
TEST(TcpTransportTest, AcceptsARenderNodeOfItsBuild) {
  const auto listener = OpenListener();
  ASSERT_NE(listener, nullptr);
  auto render_node = Dial(listener->port());
  auto accepted = listener->Accept(kStep);
  ASSERT_TRUE(IsReadyInTime(render_node));
  auto link = render_node.get();
  ASSERT_TRUE(link.has_value()) << link.error().message();
  if (!accepted.has_value() || !accepted->has_value()) {
    FAIL() << "the render node's connections were not accepted";
  }
  Link& coordinator_node = **accepted;

  EXPECT_EQ(link->render_node, base::identity::RenderNodeId{1});
  EXPECT_EQ(coordinator_node.render_node, link->render_node);
  EXPECT_EQ(coordinator_node.host, Host());
  EXPECT_EQ(link->host, Host());
  EXPECT_EQ(link->peer,
            (Endpoint{.address = kLoopback, .port = listener->port()}));
  EXPECT_EQ(coordinator_node.peer.address, kLoopback);

  ExpectCarried(*link->control, *coordinator_node.control, MessageKind::kReady);
  ExpectCarried(*coordinator_node.control, *link->control, MessageKind::kFrame);
  ExpectCarried(*coordinator_node.control, *link->control, MessageKind::kRun);
  ExpectCarried(*link->control, *coordinator_node.control,
                MessageKind::kFilmChunk);
}

// A dialer whose host no hello can name fails to connect, with
// kInvalidArgument. The host is one byte over a greeting's limit.
TEST(TcpTransportTest, FailsToConnectFromAHostNoHelloCanName) {
  const auto listener = OpenListener();
  ASSERT_NE(listener, nullptr);
  TcpDialer dialer(HostName(std::string(kMaxHostBytes + 1, 'h')));
  const auto link =
      dialer.Connect({.address = kLoopback, .port = listener->port()});
  ASSERT_FALSE(link.has_value());
  EXPECT_EQ(link.error().code(), ErrorCode::kInvalidArgument)
      << link.error().message();
}

// A render node with a longer wait than kHandshakeTimeout gets a late
// welcome. The render node that `umbra render` forks waits that long. The
// test shows two cases:
//
// 1. The coordinator node starts to accept only after kHandshakeTimeout, as it
//    does after it reads a large stage's plan. It still accepts the render
//    node.
// 2. The coordinator node closes its listener first. The render node's
//    connection is reset, and the render node stops waiting at once, with
//    kPeerGone.
TEST(TcpTransportTest, ARenderNodeThatWaitsLongerIsWelcomedLate) {
  const auto listener = OpenListener();
  ASSERT_NE(listener, nullptr);
  const Port port = listener->port();
  auto render_node = std::async(std::launch::async, [port] {
    TcpDialer dialer(Host(), std::nullopt, 4 * kHandshakeTimeout);
    return dialer.Connect({.address = kLoopback, .port = port});
  });
  EXPECT_EQ(render_node.wait_for(kHandshakeTimeout + kHandshakeTimeout / 5),
            std::future_status::timeout);
  const auto accepted = listener->Accept(kStep);
  ASSERT_TRUE(IsReadyInTime(render_node));
  const auto link = render_node.get();
  ASSERT_TRUE(link.has_value()) << link.error().message();
  ASSERT_TRUE(accepted.has_value() && accepted->has_value());
  EXPECT_EQ((*accepted)->render_node, link->render_node);

  auto closed = OpenListener();
  ASSERT_NE(closed, nullptr);
  const Port closed_port = closed->port();
  auto refused = std::async(std::launch::async, [closed_port] {
    TcpDialer dialer(Host(), std::nullopt, 4 * kHandshakeTimeout);
    return dialer.Connect({.address = kLoopback, .port = closed_port});
  });
  std::this_thread::sleep_for(kPoll * 10);
  closed.reset();
  ASSERT_EQ(refused.wait_for(kHandshakeTimeout), std::future_status::ready);
  const auto gone = refused.get();
  ASSERT_FALSE(gone.has_value());
  EXPECT_EQ(gone.error().code(), ErrorCode::kPeerGone)
      << gone.error().message();
}

// Gives an IPv4 address of this machine, other than a loopback address, of
// an interface that is up. It gives none when the machine has none.
std::optional<Ipv4Address> OtherAddress() {
  ifaddrs* interfaces = nullptr;
  if (getifaddrs(&interfaces) != 0) {
    return std::nullopt;
  }
  std::optional<Ipv4Address> found;
  for (const ifaddrs* entry = interfaces; entry != nullptr && !found;
       entry = entry->ifa_next) {
    if (entry->ifa_addr == nullptr || entry->ifa_addr->sa_family != AF_INET ||
        (entry->ifa_flags & IFF_UP) == 0U) {
      continue;
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): POSIX API.
    const auto* address = reinterpret_cast<const sockaddr_in*>(entry->ifa_addr);
    const std::uint32_t host = ntohl(address->sin_addr.s_addr);
    const Ipv4Address bytes{.octets = {
                                static_cast<std::uint8_t>(host >> 24U),
                                static_cast<std::uint8_t>(host >> 16U),
                                static_cast<std::uint8_t>(host >> 8U),
                                static_cast<std::uint8_t>(host),
                            }};
    if (!IsLoopback({.address = bytes, .port = kAnyPort})) {
      found = bytes;
    }
  }
  freeifaddrs(interfaces);
  return found;
}

// IsLoopback holds for every address of 127.0.0.0/8, and for no other. The
// cases are 127.0.0.1, 127.1.2.3, 10.0.0.5 and 0.0.0.0.
TEST(TcpTransportTest, TellsTheLoopbackFromOtherAddresses) {
  EXPECT_TRUE(IsLoopback({.address = kLoopback, .port = Port{7300}}));
  EXPECT_TRUE(
      IsLoopback({.address = {.octets = {127, 1, 2, 3}}, .port = kAnyPort}));
  EXPECT_FALSE(
      IsLoopback({.address = {.octets = {10, 0, 0, 5}}, .port = Port{7300}}));
  EXPECT_FALSE(IsLoopback({.address = kEveryAddress, .port = kAnyPort}));
}

// A coordinator node that listens on an interface's address also listens on the
// loopback, at the same port. A render node on the coordinator node's machine
// connects over the loopback, and the coordinator node sees a loopback peer.
TEST(TcpTransportTest, ListensOnTheLoopbackTooWhenGivenAnotherAddress) {
  const auto other = OtherAddress();
  if (!other.has_value()) {
    GTEST_SKIP() << "this machine has no address but the loopback";
  }
  auto listener = TcpListener::Open({.address = *other, .port = kAnyPort});
  ASSERT_TRUE(listener.has_value()) << listener.error().message();
  auto render_node = Dial((*listener)->port());
  const auto accepted = (*listener)->Accept(kStep);
  ASSERT_TRUE(IsReadyInTime(render_node));
  const auto link = render_node.get();
  ASSERT_TRUE(link.has_value()) << link.error().message();
  ASSERT_TRUE(accepted.has_value() && accepted->has_value());
  EXPECT_TRUE(IsLoopback((*accepted)->peer));
}

// How many loopback ports a test holds, so that the system soon picks one of
// them for another address.
constexpr int kHeldPorts = 512;

// How many listeners a test opens while it holds kHeldPorts. The system picks
// each port at random from thousands. With the range of ports that Linux has by
// default, a few picks in a hundred are held ports. So some of this many
// listeners meet one in nearly every run.
constexpr int kOpenedListeners = 256;

// How many descriptors this process has open. The count includes the one that
// reads the directory, in every call alike.
std::ptrdiff_t OpenDescriptors() {
  return std::ranges::distance(
      std::filesystem::directory_iterator("/proc/self/fd"),
      std::filesystem::directory_iterator());
}

// A listener at any port opens even when the port that the system picks is
// taken on the loopback. The test holds many ports on the loopback alone, and
// opens and closes one listener after another. All of them open, and none
// leaves a socket behind.
TEST(TcpTransportTest, ListensOnAnyPortWhenTheLoopbackHasPortsTaken) {
  const auto other = OtherAddress();
  if (!other.has_value()) {
    GTEST_SKIP() << "this machine has no address but the loopback";
  }
  std::vector<RawSocket> held;
  for (int i = 0; i < kHeldPorts; ++i) {
    held.push_back(ListenRaw().first);
    ASSERT_GE(held.back().get(), 0);
  }
  const auto descriptors = OpenDescriptors();
  for (int i = 0; i < kOpenedListeners; ++i) {
    const auto listener =
        TcpListener::Open({.address = *other, .port = kAnyPort});
    ASSERT_TRUE(listener.has_value()) << listener.error().message();
  }
  EXPECT_EQ(OpenDescriptors(), descriptors);
}

// A listener at a port that the caller names does not open when the loopback
// has the port taken. The error names the loopback and the port, and no socket
// stays open.
TEST(TcpTransportTest, RefusesANamedPortThatTheLoopbackHasTaken) {
  const auto other = OtherAddress();
  if (!other.has_value()) {
    GTEST_SKIP() << "this machine has no address but the loopback";
  }
  const auto [held, port] = ListenRaw();
  ASSERT_GE(held.get(), 0);
  const auto descriptors = OpenDescriptors();
  const auto listener = TcpListener::Open({.address = *other, .port = port});
  ASSERT_FALSE(listener.has_value());
  EXPECT_EQ(listener.error().code(), ErrorCode::kUnavailable);
  EXPECT_TRUE(listener.error().message().contains(
      FormatEndpoint({.address = kLoopback, .port = port})))
      << listener.error().message();
  EXPECT_EQ(OpenDescriptors(), descriptors);
}

// Both ends refuse a render node of another commit over TCP, as in memory:
//
// - Connect fails with kFailedPrecondition.
// - The error names both builds. The coordinator node's build comes from its
//   welcome.
// - The coordinator node gives no Link.
// - The coordinator node warns, and names both builds.
TEST(TcpTransportTest, RefusesARenderNodeOfAnotherBuild) {
  const auto listener = OpenListener();
  ASSERT_NE(listener, nullptr);
  const base::diagnostic::testing::LogCapture logged;
  auto render_node = Dial(listener->port(), OtherCommit());
  const bool has_accepted = HasAcceptedWhile(*listener, render_node);
  const std::string warning = logged.Text();

  ASSERT_TRUE(IsReadyInTime(render_node));
  const auto link = render_node.get();
  ASSERT_FALSE(link.has_value());
  EXPECT_EQ(link.error().code(), ErrorCode::kFailedPrecondition);
  const std::string_view error = link.error().message();
  EXPECT_TRUE(NamesBuild(error, OtherCommit())) << error;
  EXPECT_TRUE(NamesBuild(error, ThisBuild())) << error;
  EXPECT_FALSE(has_accepted);
  EXPECT_TRUE(NamesBuild(warning, OtherCommit())) << warning;
  EXPECT_TRUE(NamesBuild(warning, ThisBuild())) << warning;
}

// A coordinator node of another build refuses a render node of this build
// alike, whichever end is newer. Here the coordinator node has another commit.
TEST(TcpTransportTest, IsRefusedByACoordinatorNodeOfAnotherBuild) {
  const auto listener = OpenListener(OtherCommit());
  ASSERT_NE(listener, nullptr);
  const base::diagnostic::testing::LogCapture logged;
  auto render_node = Dial(listener->port());
  const bool has_accepted = HasAcceptedWhile(*listener, render_node);
  const std::string warning = logged.Text();

  ASSERT_TRUE(IsReadyInTime(render_node));
  const auto link = render_node.get();
  ASSERT_FALSE(link.has_value());
  EXPECT_EQ(link.error().code(), ErrorCode::kFailedPrecondition);
  const std::string_view error = link.error().message();
  EXPECT_TRUE(NamesBuild(error, OtherCommit())) << error;
  EXPECT_TRUE(NamesBuild(error, ThisBuild())) << error;
  EXPECT_FALSE(has_accepted);
  EXPECT_TRUE(NamesBuild(warning, OtherCommit())) << warning;
  EXPECT_TRUE(NamesBuild(warning, ThisBuild())) << warning;
}

// A listener refuses peers that close or send garbage, and none of them
// holds the listener up. Three peers connect:
//
// 1. One closes before its hello.
// 2. One closes halfway through the hello's message frame header.
// 3. One sends garbage.
//
// The listener refuses each one at once, in the order they connected. It
// then accepts a render node of its build within kStep. It warns once per
// refused peer.
TEST(TcpTransportTest, RefusesPeersThatCloseOrSendGarbage) {
  const auto listener = OpenListener();
  ASSERT_NE(listener, nullptr);
  RawSocket closed = ConnectRaw(listener->port());
  RawSocket halfway = ConnectRaw(listener->port());
  const RawSocket garbage = ConnectRaw(listener->port());
  ASSERT_GE(closed.get(), 0);
  ASSERT_GE(halfway.get(), 0);
  ASSERT_GE(garbage.get(), 0);
  closed.Close();
  // Six of a header's twelve bytes make a hello that begins and never ends.
  ASSERT_TRUE(halfway.HasWritten(std::string_view("\x10\0\0\0\0\0", 6)));
  halfway.Close();
  ASSERT_TRUE(garbage.HasWritten(kGarbage));

  const base::diagnostic::testing::LogCapture logged;
  ExpectAcceptsARenderNode(*listener);
  const std::string warnings = logged.Text();
  // The listener warns once for each refused peer.
  std::size_t refusals = 0;
  for (std::size_t at = warnings.find("refused"); at != std::string::npos;
       at = warnings.find("refused", at + 1)) {
    ++refusals;
  }
  EXPECT_EQ(refusals, 3U) << warnings;
}

// A render node fails to connect, with kUnavailable, when its coordinator
// node's address answers the hello with garbage. The render node neither reads
// the garbage as a welcome nor waits for one.
TEST(TcpTransportTest, RefusesACoordinatorNodeThatSendsGarbage) {
  const auto [listening, port] = ListenRaw();
  ASSERT_GE(listening.get(), 0);
  auto render_node = Dial(port);
  const RawSocket coordinator_node = AcceptRaw(listening);
  ASSERT_GE(coordinator_node.get(), 0);
  Drain(coordinator_node);
  ASSERT_TRUE(coordinator_node.HasWritten(kGarbage));

  ASSERT_TRUE(IsReadyInTime(render_node));
  const auto link = render_node.get();
  ASSERT_FALSE(link.has_value());
  EXPECT_EQ(link.error().code(), ErrorCode::kUnavailable);
}

// A render node fails to connect, with kPeerGone, when its coordinator node's
// address closes the connection without a welcome. The render node fails as
// soon as the connection closes.
TEST(TcpTransportTest, RefusesACoordinatorNodeThatCloses) {
  const auto [listening, port] = ListenRaw();
  ASSERT_GE(listening.get(), 0);
  auto render_node = Dial(port);
  RawSocket coordinator_node = AcceptRaw(listening);
  ASSERT_GE(coordinator_node.get(), 0);
  Drain(coordinator_node);
  coordinator_node.Close();

  ASSERT_TRUE(IsReadyInTime(render_node));
  const auto link = render_node.get();
  ASSERT_FALSE(link.has_value());
  EXPECT_EQ(link.error().code(), ErrorCode::kPeerGone)
      << link.error().message();
}

// A render node fails to connect, with kPeerGone, when its coordinator node's
// address resets the connection without a welcome. The system resets the
// connection of a process that ends with the hello unread.
TEST(TcpTransportTest, RefusesACoordinatorNodeThatResets) {
  const auto [listening, port] = ListenRaw();
  ASSERT_GE(listening.get(), 0);
  auto render_node = Dial(port);
  RawSocket coordinator_node = AcceptRaw(listening);
  ASSERT_GE(coordinator_node.get(), 0);
  Drain(coordinator_node);
  // A close that lingers for no time resets the connection (socket(7)).
  const linger reset{.l_onoff = 1, .l_linger = 0};
  ASSERT_EQ(setsockopt(coordinator_node.get(), SOL_SOCKET, SO_LINGER, &reset,
                       sizeof(reset)),
            0);
  coordinator_node.Close();

  ASSERT_TRUE(IsReadyInTime(render_node));
  const auto link = render_node.get();
  ASSERT_FALSE(link.has_value());
  EXPECT_EQ(link.error().code(), ErrorCode::kPeerGone)
      << link.error().message();
}

// A render node fails to connect, with kPeerGone, once its coordinator node
// stops listening. The system refuses the connection.
TEST(TcpTransportTest, RefusesACoordinatorNodeThatNoLongerListens) {
  auto [listening, port] = ListenRaw();
  ASSERT_GE(listening.get(), 0);
  listening.Close();

  TcpDialer dialer(Host());
  const auto link = dialer.Connect({.address = kLoopback, .port = port});
  ASSERT_FALSE(link.has_value());
  EXPECT_EQ(link.error().code(), ErrorCode::kPeerGone)
      << link.error().message();
}

// A render node fails to connect, with kUnavailable, when its coordinator
// node's address takes the connection and stays silent. The render node fails
// once its wait for the welcome passes. kUnavailable says that the coordinator
// node may still be there.
TEST(TcpTransportTest, GivesUpOnACoordinatorNodeThatNeverAnswers) {
  const auto [listening, port] = ListenRaw();
  ASSERT_GE(listening.get(), 0);

  TcpDialer dialer(Host(), std::nullopt, kPoll);
  const auto link = dialer.Connect({.address = kLoopback, .port = port});
  ASSERT_FALSE(link.has_value());
  EXPECT_EQ(link.error().code(), ErrorCode::kUnavailable)
      << link.error().message();
}

// Over TCP, the listener lets in only a render node that proves the cluster
// token (include/umbra/network/transport/token.h). The test shows two cases:
//
// 1. A render node of another token is refused. Its Connect fails with
//    kFailedPrecondition, and the listener gives no Link for it.
// 2. The listener goes on listening. A render node of the right token then
//    joins.
TEST(TcpTransportTest, ProvesTheClusterToken) {
  constexpr std::string_view kToken = "3f6c1a9e0b7d4e2f8a5c6b1d9e0f7a3c";
  auto listener = TcpListener::Open({.address = kLoopback, .port = kAnyPort},
                                    TokenOf(kToken));
  ASSERT_TRUE(listener.has_value()) << listener.error().message();

  const base::diagnostic::testing::LogCapture logged;
  auto stranger = Dial((*listener)->port(), ThisBuild(),
                       TokenOf("d41d8cd98f00b204e9800998ecf8427e"));
  const bool has_accepted_stranger = HasAcceptedWhile(**listener, stranger);
  ASSERT_TRUE(IsReadyInTime(stranger));
  const auto refused = stranger.get();
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code(), ErrorCode::kFailedPrecondition);
  EXPECT_TRUE(refused.error().message().contains("tokens differ"))
      << refused.error().message();
  EXPECT_FALSE(has_accepted_stranger);

  auto member = Dial((*listener)->port(), ThisBuild(), TokenOf(kToken));
  const auto accepted = (*listener)->Accept(kStep);
  ASSERT_TRUE(IsReadyInTime(member));
  const auto link = member.get();
  ASSERT_TRUE(link.has_value()) << link.error().message();
  if (!accepted.has_value() || !accepted->has_value()) {
    FAIL() << "the render node's connections were not accepted";
  }
  EXPECT_EQ((*accepted)->render_node, link->render_node);
}

// Gives the Link of a render node joined to a listener on the loopback, and
// the coordinator node's Link of it. The Links are none when the join fails.
std::pair<std::optional<Link>, std::optional<Link>> JoinedPair(
    TcpListener& listener) {
  auto render_node = Dial(listener.port());
  auto accepted = listener.Accept(kStep);
  if (!IsReadyInTime(render_node)) {
    return {};
  }
  auto link = render_node.get();
  if (!link.has_value() || !accepted.has_value() || !accepted->has_value()) {
    return {};
  }
  return {std::move(*link), std::move(**accepted)};
}

// The process sums the bytes of its connections both ways. The
// coordinator node's end of a connection counts what the render node sent as
// received, so a forked render node's traffic and a remote one's both
// count.
TEST(TcpTransportTest, TheProcessSumsTheBytesOfItsConnections) {
  const auto listener = OpenListener();
  ASSERT_NE(listener, nullptr);
  auto [render_node, coordinator_node] = JoinedPair(*listener);
  ASSERT_TRUE(render_node.has_value() && coordinator_node.has_value());
  const ProcessLinkFigures before = ReadProcessLinkFigures();
  const base::quantity::Bytes sent_before =
      render_node->control->figures().sent_bytes;

  ExpectCarried(*render_node->control, *coordinator_node->control,
                MessageKind::kReady);

  // A frame's header and its 5 bytes of payload, sent by one end and
  // received by the other, both of this process.
  const ProcessLinkFigures after = ReadProcessLinkFigures();
  const base::quantity::Bytes message_bytes =
      render_node->control->figures().sent_bytes - sent_before;
  EXPECT_GT(message_bytes, base::quantity::Bytes(5));
  EXPECT_EQ(after.sent_bytes - before.sent_bytes, message_bytes);
  EXPECT_EQ(after.received_bytes - before.received_bytes, message_bytes);
}

// A send to a peer that reads nothing stalls once the socket's buffers
// fill. The stall counts while it lasts, in the connection's figures and in
// the process's.
TEST(TcpTransportTest, AStalledSendCountsItsStallWhileItLasts) {
  const auto listener = OpenListener();
  ASSERT_NE(listener, nullptr);
  auto [render_node, coordinator_node] = JoinedPair(*listener);
  ASSERT_TRUE(render_node.has_value() && coordinator_node.has_value());
  const ProcessLinkFigures before = ReadProcessLinkFigures();
  Connection& sender = *render_node->control;

  // 64 messages of 1 MiB fill the socket's buffers many times over.
  constexpr int kMessages = 64;
  std::jthread sending([&sender] {
    const std::vector<std::byte> payload(kSmallPayloadBytes);
    for (int message = 0; message < kMessages; ++message) {
      if (!sender.Send(MessageKind::kFilmChunk, payload).has_value()) {
        return;
      }
    }
  });
  const Clock::time_point deadline = Clock::now() + kStep;
  while (Clock::now() < deadline &&
         sender.figures().send_stalled < std::chrono::milliseconds(300)) {
    std::this_thread::sleep_for(kPoll);
  }

  EXPECT_GE(sender.figures().send_stalled, std::chrono::milliseconds(300));
  EXPECT_GE(ReadProcessLinkFigures().send_stalled - before.send_stalled,
            std::chrono::milliseconds(300));
  EXPECT_LT(sender.figures().sent_messages.Value(), std::uint64_t{kMessages});
  sender.Close();
}

// Sends messages of a chunk from `sender` to a peer that reads nothing,
// until the send has stalled for a while. Checks that the socket then holds
// about kUnsentLimit not yet sent, and not the whole send buffer. Linux may
// take one segment past the limit, so the check allows twice the limit.
void ExpectUnsentWithinTheLimit(Connection& sender) {
  std::jthread sending([&sender] {
    const std::vector<std::byte> payload(kUnsentLimit.Value());
    while (sender.Send(MessageKind::kFilmChunk, payload).has_value()) {
    }
  });
  const Clock::time_point deadline = Clock::now() + kStep;
  while (Clock::now() < deadline &&
         sender.figures().send_stalled < std::chrono::milliseconds(300)) {
    std::this_thread::sleep_for(kPoll);
  }
  const auto link = sender.link();
  sender.Close();

  ASSERT_GE(sender.figures().send_stalled, std::chrono::milliseconds(300));
  ASSERT_TRUE(link.has_value());
  EXPECT_GT(link->unsent, base::quantity::Bytes(0));
  EXPECT_LE(link->unsent, 2U * kUnsentLimit);
}

// A render node's socket holds about one chunk of a film not yet sent, so a
// heartbeat written after the chunk waits little for it.
TEST(TcpTransportTest, ARenderNodeHoldsAboutAChunkUnsent) {
  const auto listener = OpenListener();
  ASSERT_NE(listener, nullptr);
  auto [render_node, coordinator_node] = JoinedPair(*listener);
  ASSERT_TRUE(render_node.has_value() && coordinator_node.has_value());

  ExpectUnsentWithinTheLimit(*render_node->control);
}

// The coordinator node's socket holds about one chunk not yet sent too.
TEST(TcpTransportTest, ACoordinatorNodeHoldsAboutAChunkUnsent) {
  const auto listener = OpenListener();
  ASSERT_NE(listener, nullptr);
  auto [render_node, coordinator_node] = JoinedPair(*listener);
  ASSERT_TRUE(render_node.has_value() && coordinator_node.has_value());

  ExpectUnsentWithinTheLimit(*coordinator_node->control);
}

}  // namespace
}  // namespace umbra::network::transport
