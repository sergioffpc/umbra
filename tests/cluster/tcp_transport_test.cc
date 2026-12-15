// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the handshake over TCP (see include/umbra/cluster/tcp_transport.h,
// and the handshake in include/umbra/cluster/transport.h), on the loopback,
// at a port the system picks, so that tests running at once never collide.
//
// Over TCP the two ends run in two threads, as on two machines: the
// coordinator's Accept in the test's thread, the render node's Connect in
// another. A coordinator listens to whatever connects, so it must also
// refuse, and promptly, a peer that is not an umbra of its build: one
// that closes before or within its hello, or sends bytes that are no frame
// at all, as a port scanner or a misdirected HTTP client would. So must a
// render node whose coordinator's address answers with such bytes. Here those
// peers are raw sockets of the test's own.
//
// Each step waits at most kStep, longer than the handshake's own timeout,
// kHandshakeTimeout, so that a step that hangs fails the test instead of
// blocking the suite.

#include "umbra/cluster/tcp_transport.h"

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
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "diagnostics_capture.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/token.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"

namespace umbra::cluster {
namespace {

using core::Error;
using core::ErrorCode;
using Clock = std::chrono::steady_clock;

// The longest a step of a test waits: beyond kHandshakeTimeout, which
// bounds every wait of a handshake that goes wrong.
constexpr std::chrono::milliseconds kStep = 2 * kHandshakeTimeout;

// How long one Accept waits while a test watches a render node's Connect.
constexpr std::chrono::milliseconds kPoll{20};

// The loopback, where the listener listens.
constexpr std::array<std::uint8_t, 4> kLoopback = {127, 0, 0, 1};

// A build other than this umbra's: the same version, built from another
// commit, as of a machine left on a branch's earlier commit.
Build OtherCommit() {
  return {.version = ThisBuild().version,
          .commit = "0123456789abcdef0123456789abcdef01234567"};
}

// What a web client sends first: twelve bytes of it read as a frame's
// header give a length of terabytes and a kind that is none.
constexpr std::string_view kGarbage = "GET / HTTP/1.1\r\nHost: umbra\r\n\r\n";

// Whether `text` names both the version and the commit of `build`.
bool NamesBuild(std::string_view text, const Build& build) {
  return text.contains(build.version) && text.contains(build.commit);
}

// A raw TCP socket of the test's own, closed when destroyed.
class RawSocket {
 public:
  // Takes over the descriptor `socket`; -1 is none.
  explicit RawSocket(int socket) : socket_(socket) {}
  RawSocket(const RawSocket&) = delete;
  RawSocket& operator=(const RawSocket&) = delete;
  // Takes over `other`'s socket, leaving it none.
  RawSocket(RawSocket&& other) noexcept
      : socket_(std::exchange(other.socket_, -1)) {}
  RawSocket& operator=(RawSocket&&) = delete;
  // Closes the socket, if any.
  ~RawSocket() { Close(); }

  // The descriptor, -1 once closed.
  [[nodiscard]] int get() const { return socket_; }
  // Closes the socket now: its peer reads the end of the stream.
  void Close() {
    if (socket_ >= 0) {
      close(socket_);
      socket_ = -1;
    }
  }
  // Writes all of `bytes`, blocking; whether it did.
  [[nodiscard]] bool HasWritten(std::string_view bytes) const {
    return std::cmp_equal(
        send(socket_, bytes.data(), bytes.size(), MSG_NOSIGNAL), bytes.size());
  }

 private:
  // The descriptor.
  int socket_;
};

// The loopback's address at `port`, for the socket calls.
sockaddr_in LoopbackAddress(std::uint16_t port) {
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(port);
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  return address;
}

// A blocking socket connected to the loopback at `port`; none on failure.
RawSocket ConnectRaw(std::uint16_t port) {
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

// A socket listening on the loopback, at a port the system picks, and that
// port; a coordinator that is not umbra.
std::pair<RawSocket, std::uint16_t> ListenRaw() {
  RawSocket socket(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  sockaddr_in address = LoopbackAddress(0);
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
  return {std::move(socket), ntohs(address.sin_port)};
}

// The next connection to `listening`, waiting at most kStep; none when
// none came.
RawSocket AcceptRaw(const RawSocket& listening) {
  pollfd ready{.fd = listening.get(), .events = POLLIN, .revents = 0};
  if (poll(&ready, 1, static_cast<int>(kStep.count())) != 1) {
    return RawSocket(-1);
  }
  return RawSocket(accept4(listening.get(), nullptr, nullptr, SOCK_CLOEXEC));
}

// Reads what has arrived on `socket` within kStep, so that closing it
// after sends no reset that could drop what it wrote.
void Drain(const RawSocket& socket) {
  pollfd ready{.fd = socket.get(), .events = POLLIN, .revents = 0};
  std::array<char, 256> bytes{};
  if (poll(&ready, 1, static_cast<int>(kStep.count())) == 1) {
    recv(socket.get(), bytes.data(), bytes.size(), MSG_DONTWAIT);
  }
}

// A listener on the loopback at a port the system picks, of `build`.
std::unique_ptr<TcpListener> OpenListener(Build build = ThisBuild()) {
  auto listener = TcpListener::Open({.address = kLoopback, .port = 0},
                                    std::nullopt, std::move(build));
  EXPECT_TRUE(listener.has_value()) << listener.error().message();
  return listener.has_value() ? std::move(*listener) : nullptr;
}

// A render node of `build` connecting to the loopback at `port`, in a thread
// of its own, holding `token` or none; its Link or its error comes in the
// future.
std::future<std::expected<Link, Error>> Dial(
    std::uint16_t port, Build build = ThisBuild(),
    std::optional<ClusterToken> token = std::nullopt) {
  return std::async(std::launch::async, [port, build = std::move(build),
                                         token = std::move(token)] {
    TcpDialer dialer(token, kHandshakeTimeout, build);
    return dialer.Connect({.address = kLoopback, .port = port});
  });
}

// The token of `text`, which must be one.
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

// Accepts on `listener` until `render_node` has finished connecting, or kStep
// has passed: whether the listener gave a Link meanwhile.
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

// Sends a message of `kind` from `sender` and checks that `receiver` receives
// it whole within kStep.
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

// Checks that `listener` accepts a render node of its build after the peers
// before it were refused: the refusals cost it no listening, and did not
// hang it.
void ExpectAcceptsARenderNode(TcpListener& listener) {
  auto render_node = Dial(listener.port());
  const auto accepted = listener.Accept(kStep);
  ASSERT_TRUE(IsReadyInTime(render_node));
  const auto link = render_node.get();
  ASSERT_TRUE(link.has_value()) << link.error().message();
  if (!accepted.has_value() || !accepted->has_value()) {
    FAIL() << "the render node's connections were not accepted";
  }
  EXPECT_EQ((*accepted)->session, link->session);
}

// A render node of the listener's build is accepted over TCP: both ends hold
// a Link of the first session, the render node's peer is the coordinator's
// endpoint, and its socket carries messages both ways.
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
  Link& coordinator = **accepted;

  EXPECT_EQ(link->session, 1U);
  EXPECT_EQ(coordinator.session, link->session);
  EXPECT_EQ(link->peer,
            (Endpoint{.address = kLoopback, .port = listener->port()}));
  EXPECT_EQ(coordinator.peer.address, kLoopback);

  ExpectCarried(*link->control, *coordinator.control, MessageKind::kJoin);
  ExpectCarried(*coordinator.control, *link->control, MessageKind::kFrame);
  ExpectCarried(*coordinator.control, *link->control, MessageKind::kRun);
  ExpectCarried(*link->control, *coordinator.control, MessageKind::kFilmChunk);
}

// A render node that waits longer than kHandshakeTimeout for its welcome,
// as the one `umbra render` forks does, is accepted by a coordinator that
// starts accepting only after that timeout, as one does once it has read a
// large stage's plan; and one whose coordinator closes its listener first
// stops waiting at once, its connection reset.
TEST(TcpTransportTest, ARenderNodeThatWaitsLongerIsWelcomedLate) {
  const auto listener = OpenListener();
  ASSERT_NE(listener, nullptr);
  const std::uint16_t port = listener->port();
  auto render_node = std::async(std::launch::async, [port] {
    TcpDialer dialer(std::nullopt, 4 * kHandshakeTimeout);
    return dialer.Connect({.address = kLoopback, .port = port});
  });
  EXPECT_EQ(render_node.wait_for(kHandshakeTimeout + kHandshakeTimeout / 5),
            std::future_status::timeout);
  const auto accepted = listener->Accept(kStep);
  ASSERT_TRUE(IsReadyInTime(render_node));
  const auto link = render_node.get();
  ASSERT_TRUE(link.has_value()) << link.error().message();
  ASSERT_TRUE(accepted.has_value() && accepted->has_value());
  EXPECT_EQ((*accepted)->session, link->session);

  auto closed = OpenListener();
  ASSERT_NE(closed, nullptr);
  const std::uint16_t closed_port = closed->port();
  auto refused = std::async(std::launch::async, [closed_port] {
    TcpDialer dialer(std::nullopt, 4 * kHandshakeTimeout);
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

// An IPv4 address of this machine other than the loopback's, of an
// interface that is up; none when it has none.
std::optional<std::array<std::uint8_t, 4>> OtherAddress() {
  ifaddrs* interfaces = nullptr;
  if (getifaddrs(&interfaces) != 0) {
    return std::nullopt;
  }
  std::optional<std::array<std::uint8_t, 4>> found;
  for (const ifaddrs* entry = interfaces; entry != nullptr && !found;
       entry = entry->ifa_next) {
    if (entry->ifa_addr == nullptr || entry->ifa_addr->sa_family != AF_INET ||
        (entry->ifa_flags & IFF_UP) == 0U) {
      continue;
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): POSIX API.
    const auto* address = reinterpret_cast<const sockaddr_in*>(entry->ifa_addr);
    const std::uint32_t host = ntohl(address->sin_addr.s_addr);
    const std::array<std::uint8_t, 4> bytes = {
        static_cast<std::uint8_t>(host >> 24U),
        static_cast<std::uint8_t>(host >> 16U),
        static_cast<std::uint8_t>(host >> 8U),
        static_cast<std::uint8_t>(host),
    };
    if (!IsLoopback({.address = bytes, .port = 0})) {
      found = bytes;
    }
  }
  freeifaddrs(interfaces);
  return found;
}

TEST(TcpTransportTest, TellsTheLoopbackFromOtherAddresses) {
  EXPECT_TRUE(IsLoopback({.address = kLoopback, .port = 7300}));
  EXPECT_TRUE(IsLoopback({.address = {127, 1, 2, 3}, .port = 0}));
  EXPECT_FALSE(IsLoopback({.address = {10, 0, 0, 5}, .port = 7300}));
  EXPECT_FALSE(IsLoopback({.address = {0, 0, 0, 0}, .port = 0}));
}

// A coordinator that listens on one interface's address listens on the
// loopback too, at the same port, so that a render node on its machine
// connects over the loopback.
TEST(TcpTransportTest, ListensOnTheLoopbackTooWhenGivenAnotherAddress) {
  const auto other = OtherAddress();
  if (!other.has_value()) {
    GTEST_SKIP() << "this machine has no address but the loopback";
  }
  auto listener = TcpListener::Open({.address = *other, .port = 0});
  ASSERT_TRUE(listener.has_value()) << listener.error().message();
  auto render_node = Dial((*listener)->port());
  const auto accepted = (*listener)->Accept(kStep);
  ASSERT_TRUE(IsReadyInTime(render_node));
  const auto link = render_node.get();
  ASSERT_TRUE(link.has_value()) << link.error().message();
  ASSERT_TRUE(accepted.has_value() && accepted->has_value());
  EXPECT_TRUE(IsLoopback((*accepted)->peer));
}

// A render node of another build is refused on both ends over TCP, as in
// memory: its Connect fails with kFailedPrecondition naming both builds,
// the coordinator's from its welcome, and the coordinator gives no Link,
// warning with both builds named.
TEST(TcpTransportTest, RefusesARenderNodeOfAnotherBuild) {
  const auto listener = OpenListener();
  ASSERT_NE(listener, nullptr);
  const core::testing::LogCapture logged;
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

// A coordinator of another build refuses a render node of this one alike,
// whichever end is the newer.
TEST(TcpTransportTest, IsRefusedByACoordinatorOfAnotherBuild) {
  const auto listener = OpenListener(OtherCommit());
  ASSERT_NE(listener, nullptr);
  const core::testing::LogCapture logged;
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

// A peer that closes before its hello, one that closes halfway through the
// hello's frame header, and one that sends garbage are each refused at
// once, in the order they connected; the render node of the listener's build
// that comes after them is still accepted, within kStep, so none of them
// held the listener up.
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
  // Six of a header's twelve bytes: the hello was begun, never finished.
  ASSERT_TRUE(halfway.HasWritten(std::string_view("\x10\0\0\0\0\0", 6)));
  halfway.Close();
  ASSERT_TRUE(garbage.HasWritten(kGarbage));

  const core::testing::LogCapture logged;
  ExpectAcceptsARenderNode(*listener);
  const std::string warnings = logged.Text();
  // One warning of a refused connection per peer.
  std::size_t refusals = 0;
  for (std::size_t at = warnings.find("refused"); at != std::string::npos;
       at = warnings.find("refused", at + 1)) {
    ++refusals;
  }
  EXPECT_EQ(refusals, 3U) << warnings;
}

// A render node whose coordinator's address answers its hello with garbage
// fails to connect, with kUnavailable, instead of reading the garbage as a
// welcome or waiting for one.
TEST(TcpTransportTest, RefusesACoordinatorThatSendsGarbage) {
  const auto [listening, port] = ListenRaw();
  ASSERT_GE(listening.get(), 0);
  auto render_node = Dial(port);
  const RawSocket coordinator = AcceptRaw(listening);
  ASSERT_GE(coordinator.get(), 0);
  Drain(coordinator);
  ASSERT_TRUE(coordinator.HasWritten(kGarbage));

  ASSERT_TRUE(IsReadyInTime(render_node));
  const auto link = render_node.get();
  ASSERT_FALSE(link.has_value());
  EXPECT_EQ(link.error().code(), ErrorCode::kUnavailable);
}

// A render node whose coordinator's address closes the connection without a
// welcome fails to connect, with kPeerGone, as soon as it closes.
TEST(TcpTransportTest, RefusesACoordinatorThatCloses) {
  const auto [listening, port] = ListenRaw();
  ASSERT_GE(listening.get(), 0);
  auto render_node = Dial(port);
  RawSocket coordinator = AcceptRaw(listening);
  ASSERT_GE(coordinator.get(), 0);
  Drain(coordinator);
  coordinator.Close();

  ASSERT_TRUE(IsReadyInTime(render_node));
  const auto link = render_node.get();
  ASSERT_FALSE(link.has_value());
  EXPECT_EQ(link.error().code(), ErrorCode::kPeerGone)
      << link.error().message();
}

// A render node whose coordinator's address resets the connection without a
// welcome, as the system does for a process that ends with the hello unread,
// fails to connect with kPeerGone too.
TEST(TcpTransportTest, RefusesACoordinatorThatResets) {
  const auto [listening, port] = ListenRaw();
  ASSERT_GE(listening.get(), 0);
  auto render_node = Dial(port);
  RawSocket coordinator = AcceptRaw(listening);
  ASSERT_GE(coordinator.get(), 0);
  Drain(coordinator);
  // A close that lingers for no time resets the connection (socket(7)).
  const linger reset{.l_onoff = 1, .l_linger = 0};
  ASSERT_EQ(setsockopt(coordinator.get(), SOL_SOCKET, SO_LINGER, &reset,
                       sizeof(reset)),
            0);
  coordinator.Close();

  ASSERT_TRUE(IsReadyInTime(render_node));
  const auto link = render_node.get();
  ASSERT_FALSE(link.has_value());
  EXPECT_EQ(link.error().code(), ErrorCode::kPeerGone)
      << link.error().message();
}

// A render node that connects once its coordinator has stopped listening is
// refused by the system, and fails to connect with kPeerGone.
TEST(TcpTransportTest, RefusesACoordinatorThatNoLongerListens) {
  auto [listening, port] = ListenRaw();
  ASSERT_GE(listening.get(), 0);
  listening.Close();

  TcpDialer dialer;
  const auto link = dialer.Connect({.address = kLoopback, .port = port});
  ASSERT_FALSE(link.has_value());
  EXPECT_EQ(link.error().code(), ErrorCode::kPeerGone)
      << link.error().message();
}

// A render node whose coordinator's address takes its connection and stays
// silent fails to connect with kUnavailable once its wait for the welcome
// passes: the coordinator may still be there.
TEST(TcpTransportTest, GivesUpOnACoordinatorThatNeverAnswers) {
  const auto [listening, port] = ListenRaw();
  ASSERT_GE(listening.get(), 0);

  TcpDialer dialer(std::nullopt, kPoll);
  const auto link = dialer.Connect({.address = kLoopback, .port = port});
  ASSERT_FALSE(link.has_value());
  EXPECT_EQ(link.error().code(), ErrorCode::kUnavailable)
      << link.error().message();
}

// Over TCP, a render node that holds the listener's cluster token proves
// it and joins; one of another token is refused, its Connect failing with
// kFailedPrecondition, and the listener gives no Link for it and goes on
// listening (include/umbra/cluster/token.h).
TEST(TcpTransportTest, ProvesTheClusterToken) {
  constexpr std::string_view kToken = "3f6c1a9e0b7d4e2f8a5c6b1d9e0f7a3c";
  auto listener =
      TcpListener::Open({.address = kLoopback, .port = 0}, TokenOf(kToken));
  ASSERT_TRUE(listener.has_value()) << listener.error().message();

  const core::testing::LogCapture logged;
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
  EXPECT_EQ((*accepted)->session, link->session);
}

}  // namespace
}  // namespace umbra::cluster
