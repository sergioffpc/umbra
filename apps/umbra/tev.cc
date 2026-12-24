// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the umbra app shows render products in tev. See tev.h.
//
// 1. At the first Begin, the display resolves tev's host. It tries each of the
//    host's addresses with a nonblocking connect, and waits at most kTevTimeout
//    for each.
// 2. At each Begin, the display names the product's channels "<var>.<channel>",
//    such as "color.R". It sends a create-image packet sized to the data
//    window.
// 3. At each Update, the display sends an update-image packet for the region.
//    It sizes the packet once for all the values. It rounds the values of half
//    vars to half first, a block at a time.
// 4. Every send waits at most kTevTimeout for room. A timeout or an error warns
//    once, and closes the connection for the rest of the render. So a tev that
//    has closed or stopped holds the render back no longer than that.
//
// The packets. Every packet opens with its size in bytes, 4 bytes long, and its
// type, 1 byte. The fields follow, in this order:
//
//   create image             update image
//   ─────────────────────    ──────────────────────────────────────
//   take the focus: no       take the focus: no
//   name of the image        name of the image
//   width, height            number of channels
//   number of channels       name of each channel
//   name of each channel     x, y, width, height of the region
//                            offset of each channel
//                            stride of each channel
//                            the values
//
// The values go var after var, as the render buffers hold them, with all the
// channels of a pixel together. The offset of a channel is the index of its
// first value, and the stride is the step from one pixel to the next. Take a
// region of 2 pixels, with a color of 4 channels and a depth of 1:
//
//   index   0  1  2  3  4  5  6  7  8  9
//   value   R  G  B  A  R  G  B  A  Z  Z
//           pixel 0     pixel 1     0  1
//
//   channel   R  G  B  A  Z
//   offset    0  1  2  3  8
//   stride    4  4  4  4  1
//
// Sources:
// - tev, https://github.com/Tom94/tev, src/Ipc.cpp; the packets and the numbers
//   of their types.

#include "tev.h"

#include <netdb.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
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
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/image/channels.h"

namespace umbra {
namespace {

using base::core::Error;
using base::core::ErrorCode;

// tev reads the integers and floats of a packet little-endian.
static_assert(std::endian::native == std::endian::little);

// The display of tev on the loopback, at its default port.
constexpr std::string_view kTev = "tev";
// The scheme and the "//" that open a tev URL, which names its host.
constexpr std::string_view kTevUrl = "tev://";

// Whether `text` starts with `prefix` in any case. `prefix` holds lowercase
// letters and punctuation. A URL's scheme is case-insensitive (RFC 3986,
// section 3.1), so "TEV://" matches "tev://".
bool HasPrefixInAnyCase(std::string_view text, std::string_view prefix) {
  return text.size() >= prefix.size() &&
         std::ranges::equal(
             text.substr(0, prefix.size()), prefix,
             [](char letter, char lower) {
               return std::tolower(static_cast<unsigned char>(letter)) == lower;
             });
}

// The host and port of a tev URL's authority, unparsed.
struct HostPort {
  // The host, never empty. An IPv6 host is without its brackets.
  // NOLINTNEXTLINE(umbra-unit-field): the URL's text, before it is a name.
  std::string_view host;
  // The text after the colon that ends the host, if there is one.
  // NOLINTNEXTLINE(umbra-unit-field): the URL's text, before it is a port.
  std::optional<std::string_view> port;
};

// The kInvalidArgument error of --display's `text`, for the reason `why`.
// The error names the forms that --display takes.
Error InvalidDisplay(std::string_view text, std::string_view why) {
  return {ErrorCode::kInvalidArgument,
          std::format("invalid --display '{}': {}; the display is tev, or "
                      "tev://<host>[:<port>] with an IPv6 host in brackets",
                      text, why)};
}

// Splits `authority` into its host and port. `authority` is the part of
// --display's `text` after "tev://", "<host>[:<port>]". It parses as a URL's
// authority without its user part (RFC 3986, section 3.2). An IPv6 address
// has colons of its own, so it goes in brackets: "[::1]:14158" (section
// 3.2.2). Without brackets, the colon that ends the host is ambiguous. So
// more than one colon outside brackets is refused. The result drops the
// brackets, since getaddrinfo takes the bare address.
std::expected<HostPort, Error> SplitHostPort(std::string_view text,
                                             std::string_view authority) {
  HostPort parts;
  std::string_view after;
  if (authority.starts_with('[')) {
    const std::size_t close = authority.find(']');
    if (close == std::string_view::npos || close == 1) {
      return std::unexpected(
          InvalidDisplay(text, "a bracketed host is '[<address>]'"));
    }
    parts.host = authority.substr(1, close - 1);
    after = authority.substr(close + 1);
    if (!after.empty() && !after.starts_with(':')) {
      return std::unexpected(
          InvalidDisplay(text, "only ':<port>' may follow ']'"));
    }
  } else if (std::ranges::count(authority, ':') > 1) {
    return std::unexpected(
        InvalidDisplay(text, "an IPv6 host goes in brackets, as '[::1]'"));
  } else {
    parts.host = authority.substr(0, authority.find(':'));
    after = authority.substr(parts.host.size());
  }
  if (parts.host.empty()) {
    return std::unexpected(InvalidDisplay(text, "the host is missing"));
  }
  if (!after.empty()) {
    parts.port = after.substr(1);
  }
  return parts;
}

// Waits at most kTevTimeout until `descriptor` can be written to. Returns
// 0, or the errno of why it cannot. A signal that interrupts the wait starts
// it again for the whole time, so a signal may lengthen the wait.
int AwaitWritable(int descriptor) {
  pollfd writable{.fd = descriptor, .events = POLLOUT, .revents = 0};
  // poll takes its timeout as a count of milliseconds.
  const int timeout = static_cast<int>(kTevTimeout.count());
  int ready = poll(&writable, 1, timeout);
  while (ready < 0 && errno == EINTR) {
    ready = poll(&writable, 1, timeout);
  }
  if (ready == 0) {
    return ETIMEDOUT;
  }
  return ready < 0 ? errno : 0;
}

// Sends what `descriptor` takes of `bytes` once it has room, within
// kTevTimeout. Returns how many bytes it took, which is 0 when a signal
// interrupts the send. Otherwise returns the errno of why it cannot.
// MSG_NOSIGNAL keeps a closed tev from raising SIGPIPE, which ends umbra.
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

// Connects the nonblocking socket `descriptor` to `info`'s address within
// kTevTimeout. Returns 0, or the errno of the failure.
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

// A nonblocking socket of `info`'s kind, connected to `info`'s address, or
// the errno of the failure.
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

// A nonblocking socket connected to `address`. It tries each resolved
// address in turn. When none connects, the error is the last one tried.
std::expected<int, Error> Connect(const TevAddress& address) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* found = nullptr;
  // getaddrinfo takes the host and the port as two C strings.
  const std::string host(address.host.Text());
  const std::string port = std::format("{}", address.port);
  if (const int status =
          getaddrinfo(host.c_str(), port.c_str(), &hints, &found);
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

// `address` as a tev URL's authority, "<host>:<port>". An IPv6 host goes
// back in the brackets that SplitHostPort took off, so the port stands
// apart.
std::string Endpoint(const TevAddress& address) {
  if (address.host.Text().contains(':')) {
    return std::format("[{}]:{}", address.host, address.port);
  }
  return std::format("{}:{}", address.host, address.port);
}

// How many channels of `var` have a name and are shown. They are the var's
// first channels.
std::size_t ShownChannels(const contract::product::RenderedVar& var) {
  return coordinator::image::ChannelNames(var.var->source, var.var->channels)
      .size();
}

}  // namespace

std::expected<TevAddress, Error> ParseDisplay(std::string_view text) {
  TevAddress address;
  if (text == kTev) {
    return address;
  }
  if (!HasPrefixInAnyCase(text, kTevUrl)) {
    return std::unexpected(
        InvalidDisplay(text, HasPrefixInAnyCase(text, "tev:")
                                 ? "a host follows 'tev://', not 'tev:'"
                                 : "unknown display"));
  }
  const std::string_view authority = text.substr(kTevUrl.size());
  // A URL's authority ends at its path, query or fragment, and a user part
  // ends at '@'. tev's URL has none of them.
  if (authority.find_first_of("/?#@") != std::string_view::npos) {
    return std::unexpected(
        InvalidDisplay(text, "a tev URL has only a host and a port"));
  }
  const auto parts = SplitHostPort(text, authority);
  if (!parts.has_value()) {
    return std::unexpected(parts.error());
  }
  address.host = base::identity::HostName(std::string(parts->host));
  if (parts->port.has_value()) {
    const auto port = cli::ParsePort(*parts->port, "--display");
    if (!port.has_value()) {
      return std::unexpected(InvalidDisplay(text, port.error().message()));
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

// NOLINTNEXTLINE(umbra-unit-parameter): a count of the vector's elements.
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
  // Rounds a block at a time into a buffer small enough to stay in the
  // cache. Free of the packet's growth, the loop compiles to the processor's
  // vector conversions. Each block then goes in one append.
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

void TevDisplay::Begin(const contract::product::RenderProduct& product,
                       std::span<const contract::product::RenderedVar> vars) {
  product_ = &product;
  vars_ = vars;
  channels_.clear();
  for (const contract::product::RenderedVar& var : vars) {
    for (const std::string_view channel :
         coordinator::image::ChannelNames(var.var->source, var.var->channels)) {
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

void TevDisplay::Update(const contract::product::PixelWindow& region) {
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
  // tev's image is the data window, so the region goes relative to the
  // window's top left pixel.
  const contract::product::PixelWindow& window = product_->window;
  const base::math::Vector2i<base::math::Raster> offset =
      region.first - window.first;
  packet_.Put(offset.x());
  packet_.Put(offset.y());
  packet_.Put(static_cast<std::int32_t>(region.width()));
  packet_.Put(static_cast<std::int32_t>(region.height()));
  PutLayout(region);
  // Sizes the packet for every var's values at once.
  const auto count = static_cast<std::size_t>(region.width()) *
                     static_cast<std::size_t>(region.height());
  std::size_t values = 0;
  for (const contract::product::RenderedVar& var : vars_) {
    values += count * var.var->channels.Value();
  }
  packet_.Reserve(values * sizeof(float));
  for (const contract::product::RenderedVar& var : vars_) {
    PutPixels(var, region);
  }
  Send();
}

void TevDisplay::PutLayout(const contract::product::PixelWindow& region) {
  // Each var's pixels follow the previous var's, row by row, as its render
  // buffer holds them, with the channels interleaved. Take a var whose values
  // start at value o. Its channel c has its first value at o + c, and the
  // next pixel's value `channels` values later. Every channel of a var is
  // sent, named or not, so the offsets count them all.
  const auto count = static_cast<std::size_t>(region.width()) *
                     static_cast<std::size_t>(region.height());
  std::size_t first_value = 0;
  for (const contract::product::RenderedVar& var : vars_) {
    for (std::size_t channel = 0; channel < ShownChannels(var); ++channel) {
      packet_.Put(static_cast<std::int64_t>(first_value + channel));
    }
    first_value += count * var.var->channels.Value();
  }
  for (const contract::product::RenderedVar& var : vars_) {
    for (std::size_t channel = 0; channel < ShownChannels(var); ++channel) {
      packet_.Put(static_cast<std::int64_t>(var.var->channels.Value()));
    }
  }
}

void TevDisplay::PutPixels(const contract::product::RenderedVar& var,
                           const contract::product::PixelWindow& region) {
  const contract::product::PixelWindow& window = product_->window;
  const auto window_width = static_cast<std::size_t>(window.width());
  const std::size_t channels = var.var->channels.Value();
  const std::size_t values =
      static_cast<std::size_t>(region.width()) * channels;
  const bool is_half = var.var->type == contract::product::ChannelType::kHalf;
  // The render buffer covers the whole data window. So each row of the
  // region is a contiguous run of `values` floats. The row's and the
  // region's offsets in the window locate it.
  for (std::int32_t row = region.first.y(); row < region.end.y(); ++row) {
    const std::size_t first =
        (static_cast<std::size_t>(row - window.first.y()) * window_width) +
        static_cast<std::size_t>(region.first.x() - window.first.x());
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
