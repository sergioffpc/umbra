// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the umbra app shows render products in tev.
//
// 1. At the first Begin, resolve tev's host and try each of its addresses
//    with a nonblocking connect, waiting at most kTevTimeoutMs for each.
// 2. At each Begin, name the product's channels "<var>.<channel>" and send
//    a create-image packet sized to its data window.
// 3. At each Update, send an update-image packet for the region: the
//    region's offset in the data window and its size, then for every shown
//    channel the offset of its first value and its stride, then each var's
//    values row by row, all channels of a pixel together, as its render
//    buffer holds them, the packet sized for them all once. Half vars are
//    rounded to half first, a block at a time.
// 4. Every send waits at most kTevTimeoutMs for room; a timeout or an error
//    warns once and closes the connection for the rest of the render, so a
//    slow or closed tev never holds the render back.

#include "tev.h"

#include <netdb.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "command_line.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/delegate/session.h"
#include "umbra/device/image.h"
#include "umbra/render/channels.h"

namespace umbra {
namespace {

using core::Error;
using core::ErrorCode;

// tev reads the integers and floats of a packet little-endian.
static_assert(std::endian::native == std::endian::little);

// The host and port of the text after "tev:", unparsed.
struct HostPort {
  // Empty for the default host; an IPv6 host without its brackets.
  std::string_view host;
  // The text after the colon that ends the host, if there is one.
  std::optional<std::string_view> port;
};

// The kInvalidArgument error of a malformed host in --display's `text`, for
// the reason `why`.
Error InvalidHost(std::string_view text, std::string_view why) {
  return {ErrorCode::kInvalidArgument,
          std::format("invalid host in --display 'tev:{}': {}", text, why)};
}

// The host and port of `text`, "[<host>][:<port>]". An IPv6 address has
// colons of its own, so it goes in brackets, "[::1]:14158", as in a URL
// (RFC 3986, section 3.2.2); without them the colon that ends the host
// would be ambiguous, so more than one colon outside brackets is refused.
// The brackets are dropped, since getaddrinfo takes the bare address.
std::expected<HostPort, Error> SplitHostPort(std::string_view text) {
  HostPort parts;
  std::string_view after = text;
  if (text.starts_with('[')) {
    const std::size_t close = text.find(']');
    if (close == std::string_view::npos || close == 1) {
      return std::unexpected(
          InvalidHost(text, "a bracketed host is '[<address>]'"));
    }
    parts.host = text.substr(1, close - 1);
    after = text.substr(close + 1);
    if (!after.empty() && !after.starts_with(':')) {
      return std::unexpected(
          InvalidHost(text, "only ':<port>' may follow ']'"));
    }
  } else if (std::ranges::count(text, ':') > 1) {
    return std::unexpected(
        InvalidHost(text, "an IPv6 host goes in brackets, as '[::1]'"));
  } else {
    parts.host = text.substr(0, text.find(':'));
    after = text.substr(parts.host.size());
  }
  if (!after.empty()) {
    parts.port = after.substr(1);
  }
  return parts;
}

// Waits until `descriptor` can be written to, for at most kTevTimeoutMs: 0,
// or the errno of why it cannot. A wait interrupted by a signal is waited
// again, for the whole time, so a signal may lengthen it.
int AwaitWritable(int descriptor) {
  pollfd writable{.fd = descriptor, .events = POLLOUT, .revents = 0};
  int ready = poll(&writable, 1, kTevTimeoutMs);
  while (ready < 0 && errno == EINTR) {
    ready = poll(&writable, 1, kTevTimeoutMs);
  }
  if (ready == 0) {
    return ETIMEDOUT;
  }
  return ready < 0 ? errno : 0;
}

// Sends what `descriptor` takes of `bytes` once it has room, within
// kTevTimeoutMs: how many bytes it took, possibly 0 when interrupted, or
// the errno of why it cannot. MSG_NOSIGNAL keeps a closed tev from raising
// SIGPIPE, which would kill umbra.
std::expected<std::size_t, int> SendSome(int descriptor,
                                         std::span<const std::byte> bytes) {
  if (const int waited = AwaitWritable(descriptor); waited != 0) {
    return std::unexpected(waited);
  }
  const auto sent = send(descriptor, bytes.data(), bytes.size(), MSG_NOSIGNAL);
  if (sent > 0) {
    return static_cast<std::size_t>(sent);
  }
  if (sent == 0) {
    return std::unexpected(ECONNRESET);
  }
  if (errno == EAGAIN || errno == EINTR) {
    return 0;
  }
  return std::unexpected(errno);
}

// Connects `descriptor`, a nonblocking socket, to `info`'s address within
// kTevTimeoutMs: 0, or the errno of the failure.
int ConnectWithin(int descriptor, const addrinfo& info) {
  if (connect(descriptor, info.ai_addr, info.ai_addrlen) == 0) {
    return 0;
  }
  if (errno != EINPROGRESS) {
    return errno;
  }
  if (const int waited = AwaitWritable(descriptor); waited != 0) {
    return waited;
  }
  // Connecting again gives the outcome: EISCONN once connected.
  if (connect(descriptor, info.ai_addr, info.ai_addrlen) == 0 ||
      errno == EISCONN) {
    return 0;
  }
  return errno;
}

// A nonblocking socket of `info`'s, connected to its address, or the errno
// of the failure.
std::expected<int, int> ConnectTo(const addrinfo& info) {
  const int descriptor =
      socket(info.ai_family,
             static_cast<int>(static_cast<unsigned int>(info.ai_socktype) |
                              static_cast<unsigned int>(SOCK_NONBLOCK)),
             info.ai_protocol);
  if (descriptor < 0) {
    return std::unexpected(errno);
  }
  if (const int error = ConnectWithin(descriptor, info); error != 0) {
    close(descriptor);
    return std::unexpected(error);
  }
  return descriptor;
}

// A nonblocking socket connected to `address`, trying each of its
// resolved addresses in turn, or why there is none: the error of the last
// one tried.
std::expected<int, Error> Connect(const TevAddress& address) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* found = nullptr;
  const std::string port = std::to_string(address.port);
  if (const int status =
          getaddrinfo(address.host.c_str(), port.c_str(), &hints, &found);
      status != 0) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable, gai_strerror(status)));
  }
  std::expected<int, Error> connected = std::unexpected(
      Error(ErrorCode::kUnavailable, "the host has no address"));
  for (const addrinfo* info = found; info != nullptr; info = info->ai_next) {
    const std::expected<int, int> socket = ConnectTo(*info);
    if (socket.has_value()) {
      connected = *socket;
      break;
    }
    connected =
        std::unexpected(Error(ErrorCode::kUnavailable,
                              std::generic_category().message(socket.error())));
  }
  freeaddrinfo(found);
  return connected;
}

// `address` as --display names it, "<host>:<port>", with an IPv6 host back
// in the brackets SplitHostPort took off, so that the port stands apart.
std::string Endpoint(const TevAddress& address) {
  if (address.host.contains(':')) {
    return std::format("[{}]:{}", address.host, address.port);
  }
  return std::format("{}:{}", address.host, address.port);
}

// How many channels of `var` have a name and are shown: its first ones.
std::size_t ShownChannels(const delegate::RenderedVar& var) {
  return render::ChannelNames(var.var->source, var.var->channels).size();
}

}  // namespace

std::expected<TevAddress, Error> ParseDisplay(std::string_view text) {
  constexpr std::string_view kTev = "tev";
  if (!text.starts_with(kTev) ||
      (text.size() > kTev.size() && text.at(kTev.size()) != ':')) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("unknown display '{}': the display is "
                          "tev[:<host>[:<port>]]",
                          text)));
  }
  TevAddress address;
  if (text.size() <= kTev.size()) {
    return address;
  }
  const auto parts = SplitHostPort(text.substr(kTev.size() + 1));
  if (!parts.has_value()) {
    return std::unexpected(parts.error());
  }
  if (!parts->host.empty()) {
    address.host = parts->host;
  }
  if (parts->port.has_value()) {
    const auto port = cli::ParsePort(*parts->port, "--display");
    if (!port.has_value()) {
      return std::unexpected(port.error());
    }
    address.port = *port;
  }
  return address;
}

void Packet::Start(PacketType type) {
  bytes_.clear();
  // The size, filled in by Seal once the packet is complete.
  Put(std::uint32_t{0});
  Put(type);
}

void Packet::Reserve(std::size_t bytes) {
  const std::size_t needed = bytes_.size() + bytes;
  if (needed > bytes_.capacity()) {
    bytes_.reserve(std::max(needed, 2 * bytes_.capacity()));
  }
}

void Packet::PutFloats(std::span<const float> values) {
  const auto bytes = std::as_bytes(values);
  bytes_.insert(bytes_.end(), bytes.begin(), bytes.end());
}

void Packet::PutHalves(std::span<const float> values) {
  // Rounded a block at a time into a buffer small enough to stay in the
  // cache, where the loop, free of the packet's growth, compiles to the
  // processor's vector conversions; then each block goes in one append.
  while (!values.empty()) {
    const std::size_t count = std::min(values.size(), halves_.size());
    std::ranges::transform(
        values.first(count), halves_.begin(), [](float value) {
          // Rounds to the nearest half, ties to even, as OpenEXR does.
          return static_cast<float>(static_cast<_Float16>(value));
        });
    PutFloats(std::span(halves_).first(count));
    values = values.subspan(count);
  }
}

void Packet::PutString(std::string_view text) {
  const auto bytes = std::as_bytes(std::span(text));
  bytes_.insert(bytes_.end(), bytes.begin(), bytes.end());
  bytes_.push_back(std::byte{0});
}

std::span<const std::byte> Packet::Seal() {
  const auto size = static_cast<std::uint32_t>(bytes_.size());
  std::ranges::copy(std::as_bytes(std::span(&size, 1)), bytes_.begin());
  return bytes_;
}

TevDisplay::TevDisplay(TevAddress address) : address_(std::move(address)) {}

TevDisplay::~TevDisplay() { Close(); }

void TevDisplay::ConnectOnce() {
  if (connection_ != Connection::kNotTried) {
    return;
  }
  const auto connected = Connect(address_);
  if (!connected.has_value()) {
    connection_ = Connection::kClosed;
    UMBRA_LOG_WARNING(kCore,
                      "cannot reach tev at {} ({}); rendering without it",
                      Endpoint(address_), connected.error().message());
    return;
  }
  socket_ = *connected;
  connection_ = Connection::kOpen;
}

void TevDisplay::Send() {
  std::span<const std::byte> left = packet_.Seal();
  while (!left.empty()) {
    const std::expected<std::size_t, int> sent = SendSome(socket_, left);
    if (!sent.has_value()) {
      UMBRA_LOG_WARNING(kCore, "lost tev at {} ({}); rendering without it",
                        Endpoint(address_),
                        std::generic_category().message(sent.error()));
      Close();
      return;
    }
    left = left.subspan(*sent);
  }
}

void TevDisplay::Close() {
  if (socket_ >= 0) {
    close(socket_);
    socket_ = -1;
  }
  connection_ = Connection::kClosed;
}

void TevDisplay::Begin(const delegate::RenderProduct& product,
                       std::span<const delegate::RenderedVar> vars) {
  product_ = &product;
  vars_ = vars;
  channels_.clear();
  for (const delegate::RenderedVar& var : vars) {
    for (const std::string_view channel :
         render::ChannelNames(var.var->source, var.var->channels)) {
      channels_.push_back(std::format("{}.{}", var.var->name, channel));
    }
  }
  ConnectOnce();
  if (connection_ != Connection::kOpen) {
    return;
  }
  packet_.Start(PacketType::kCreateImage);
  packet_.Put(std::uint8_t{0});  // Grab focus: no.
  packet_.PutString(product.file);
  packet_.Put(static_cast<std::int32_t>(product.window.width()));
  packet_.Put(static_cast<std::int32_t>(product.window.height()));
  packet_.Put(static_cast<std::int32_t>(channels_.size()));
  for (const std::string& channel : channels_) {
    packet_.PutString(channel);
  }
  Send();
}

void TevDisplay::Update(const device::PixelWindow& region) {
  if (product_ == nullptr || connection_ != Connection::kOpen ||
      channels_.empty()) {
    return;
  }
  packet_.Start(PacketType::kUpdateImageV3);
  packet_.Put(std::uint8_t{0});  // Grab focus: no.
  packet_.PutString(product_->file);
  packet_.Put(static_cast<std::int32_t>(channels_.size()));
  for (const std::string& channel : channels_) {
    packet_.PutString(channel);
  }
  // tev's image is the data window, so the region goes relative to its top
  // left pixel.
  const device::PixelWindow& window = product_->window;
  packet_.Put(static_cast<std::int32_t>(region.x_min - window.x_min));
  packet_.Put(static_cast<std::int32_t>(region.y_min - window.y_min));
  packet_.Put(static_cast<std::int32_t>(region.width()));
  packet_.Put(static_cast<std::int32_t>(region.height()));
  PutLayout(region);
  // Every var's values, sized for at once.
  const auto count = static_cast<std::size_t>(region.width()) *
                     static_cast<std::size_t>(region.height());
  std::size_t values = 0;
  for (const delegate::RenderedVar& var : vars_) {
    values += count * var.var->channels;
  }
  packet_.Reserve(values * sizeof(float));
  for (const delegate::RenderedVar& var : vars_) {
    PutPixels(var, region);
  }
  Send();
}

void TevDisplay::PutLayout(const device::PixelWindow& region) {
  // Each var's pixels as its render buffer holds them, its channels
  // interleaved, row by row, after the last var's. So channel c of a var
  // whose values start at value o has its first value at o + c and the next
  // pixel's `channels` values later. Every channel of a var is sent, named
  // or not, so the offsets count them all.
  const auto count = static_cast<std::size_t>(region.width()) *
                     static_cast<std::size_t>(region.height());
  std::size_t first_value = 0;
  for (const delegate::RenderedVar& var : vars_) {
    for (std::size_t channel = 0; channel < ShownChannels(var); ++channel) {
      packet_.Put(static_cast<std::int64_t>(first_value + channel));
    }
    first_value += count * var.var->channels;
  }
  for (const delegate::RenderedVar& var : vars_) {
    for (std::size_t channel = 0; channel < ShownChannels(var); ++channel) {
      packet_.Put(static_cast<std::int64_t>(var.var->channels));
    }
  }
}

void TevDisplay::PutPixels(const delegate::RenderedVar& var,
                           const device::PixelWindow& region) {
  const device::PixelWindow& window = product_->window;
  const auto window_width = static_cast<std::size_t>(window.width());
  const std::size_t channels = var.var->channels;
  const std::size_t values =
      static_cast<std::size_t>(region.width()) * channels;
  const bool is_half = var.var->type == delegate::ChannelType::kHalf;
  // The render buffer covers the whole data window, so each row of the
  // region is a contiguous run of `values` floats, found from the row's
  // and the region's offsets in the window.
  for (std::int32_t row = region.y_min; row < region.y_end; ++row) {
    const std::size_t first =
        (static_cast<std::size_t>(row - window.y_min) * window_width) +
        static_cast<std::size_t>(region.x_min - window.x_min);
    const std::span<const float> row_values =
        var.pixels.subspan(first * channels, values);
    if (is_half) {
      packet_.PutHalves(row_values);
    } else {
      packet_.PutFloats(row_values);
    }
  }
}

void TevDisplay::End() {
  product_ = nullptr;
  vars_ = {};
}

}  // namespace umbra
