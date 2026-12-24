// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The display that shows the images of a render in tev, while they render. tev
// is an image viewer, a program of its own that runs beside umbra
// (https://github.com/Tom94/tev).
//
// A display is umbra's interface for showing a render while it runs
// (include/umbra/coordinator/image/display.h). An image is noisy at first, and
// the noise fades as more samples of each pixel come in. The coordinator node,
// the process that directs the render, adds up the samples. Each time it has
// added some, it calls the display.
//
// What tev shows. Each render product, one image file of the render, has an
// image in tev per frame. That image has:
//
// - the name of the product's file;
// - the size of its data window, the rectangle of pixels that is rendered
//   (include/umbra/contract/product/image.h);
// - the channels of the product's OpenEXR file. A channel is one number per
//   pixel, such as the red of the color
//   (include/umbra/coordinator/image/channels.h).
//
// How it gets there. tev listens for other programs on a TCP port. The display
// connects to it and sends packets:
//
//   umbra                                  tev
//     ─── create an image: name, size ───▶  opens an empty image
//     ─── update it: all its pixels ─────▶  shows a noisy image
//     ─── update it: all its pixels ─────▶  shows a cleaner one
//
// A viewer is an extra, and must not make a render fail. So a display that
// cannot reach tev, or loses it, warns once and shows nothing more. The render
// goes on.

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/image/display.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// The longest that one wait on tev lasts: for a connection to one address, or
// for tev to take more bytes.
inline constexpr std::chrono::milliseconds kTevTimeout{1000};

// The address where tev listens.
struct TevAddress {
  // A host name or a numeric IPv4 or IPv6 address, resolved when the display
  // connects. An IPv6 address is kept without the brackets that a tev URL
  // puts it in.
  base::identity::HostName host{"127.0.0.1"};
  // The TCP port, from 1 to 65535. tev's default is 14158.
  base::identity::Port port{14158};
};

// Parses the address that --display's `text` gives. It takes two forms:
// - "tev", tev on the loopback at its default port;
// - a URL, "tev://<host>[:<port>]".
// The URL's host and port parse as a URL's authority does (RFC 3986,
// section 3.2). An IPv6 host goes in brackets: "tev://[::1]:14158". The
// scheme may be in any case, as a URL's may. Fails with kInvalidArgument,
// naming both forms, for:
// - another display or scheme;
// - a host after "tev:" without "//";
// - a URL with a user, path, query or fragment;
// - a missing host, or an IPv6 host without brackets;
// - a port that is not a number from 1 to 65535.
[[nodiscard]] std::expected<TevAddress, base::core::Error> ParseDisplay(
    std::string_view text);

// The types of tev's packets that umbra sends, with tev's numbers for them.
enum class PacketType : std::uint8_t {
  // Creates an image with a name, a size and channel names.
  kCreateImage = 4,
  // Sets a rectangle of an image's channels. For each channel, the packet says
  // where its first value is, and how far apart its values are: its offset and
  // its stride. So channels that lie mixed in memory, as R G B A R G B A, go
  // as they are.
  kUpdateImageV3 = 6,
};

// A packet of tev's protocol, built in place. It holds its size, which
// counts the size itself, then its type and its fields. Every field is
// little-endian, and a NUL follows each string.
class Packet {
 public:
  // Starts a packet of `type`, and drops the packet built so far.
  void Start(PacketType type);
  // Appends `value`'s bytes as they lie in memory. They are little-endian on
  // every host that umbra builds for.
  template <typename T>
  void Put(const T& value) {
    const auto bytes = std::as_bytes(std::span(&value, 1));
    bytes_.insert(bytes_.end(), bytes.begin(), bytes.end());
  }
  // Makes room for `bytes` more bytes, so that appending them grows the
  // packet at most once. The next Start keeps the room. So a packet no
  // larger than an earlier one is built without growing. The packet grows at
  // least twofold, so packets that grow a little each time seldom grow.
  // NOLINTNEXTLINE(umbra-unit-parameter): a count of the vector's elements.
  void Reserve(std::size_t bytes);
  // Appends the bytes of `values`.
  void PutFloats(std::span<const float> values);
  // Appends the bytes of `values`, each rounded to the nearest half and
  // stored as a float. A half is a floating-point number of 16 bits, with
  // fewer digits than a float. Ties round to even. So tev shows what an
  // OpenEXR file of half channels holds. The cost is about a copy of the
  // bytes.
  void PutHalves(std::span<const float> values);
  // Appends `text` and a NUL.
  void PutString(std::string_view text);
  // Writes the packet's size, and returns its bytes, valid until the next
  // Start.
  [[nodiscard]] std::span<const std::byte> Seal() UMBRA_LIFETIMEBOUND;

 private:
  // The number of values PutHalves rounds at a time. The block is 16 KiB of
  // floats, which stays in the first-level cache from rounding to append.
  static constexpr std::size_t kHalfBlock = 4096;

  // The packet so far, from its 4-byte size on. The size is 0 until Seal
  // writes it.
  std::vector<std::byte> bytes_;
  // Where PutHalves rounds a block of values before it appends them. The
  // contents mean nothing between calls.
  std::array<float, kHalfBlock> halves_{};
};

// Shows the products in the tev at an address. The display connects as the
// first product begins. It warns once and shows nothing more when it cannot
// connect, or when the connection drops or stalls for kTevTimeout.
//
// The coordinator node waits for each call to return. Each wait on tev lasts
// at most kTevTimeout, but one call may wait several times. Connecting tries
// each address of the host in turn. Sending goes on for as long as tev keeps
// taking bytes.
class TevDisplay final : public coordinator::image::Display {
 public:
  // A display for the tev at `address`. It connects only at the first Begin.
  explicit TevDisplay(TevAddress address);
  TevDisplay(const TevDisplay&) = delete;
  TevDisplay& operator=(const TevDisplay&) = delete;
  TevDisplay(TevDisplay&&) = delete;
  TevDisplay& operator=(TevDisplay&&) = delete;
  // Closes the connection, if open.
  ~TevDisplay() override;

  // Creates the product's image in tev, sized to its data window, with a
  // channel "<var>.<channel>" for every named channel of every var.
  void Begin(const contract::product::RenderProduct& product,
             std::span<const contract::product::RenderedVar> vars) override;
  // Sends the pixels of `region` of every var to the product's image.
  void Update(const contract::product::PixelWindow& region) override;
  // Forgets the product, whose pixels are no longer valid. Keeps the
  // connection for the next product.
  void End() override;

 private:
  // Whether the display is connected, has not tried yet, or has given up.
  enum class Connection : std::uint8_t { kNotTried, kOpen, kClosed };

  // Connects the first time it is called. Warns when it cannot.
  void ConnectOnce();
  // Sends the packet built. When it cannot, warns and closes.
  void Send();
  // Closes the connection, for good.
  void Close();
  // Appends to the packet where the values of each channel in `region` are.
  void PutLayout(const contract::product::PixelWindow& region);
  // Appends to the packet the values of `var` over `region`.
  void PutPixels(const contract::product::RenderedVar& var,
                 const contract::product::PixelWindow& region);

  // Where tev listens. Warnings name it too.
  TevAddress address_;
  // The connection's state. It never returns to kNotTried, since a display
  // tries to connect once per render.
  Connection connection_ = Connection::kNotTried;
  // The socket, while the connection is open.
  int socket_ = -1;
  // The product shown, between Begin and End; null outside them.
  const contract::product::RenderProduct* UMBRA_NULLABLE product_ = nullptr;
  // The product's vars. The render owns their pixels and keeps them valid
  // until End.
  std::span<const contract::product::RenderedVar> vars_;
  // The names of the channels shown, "<var>.<channel>", in the order of the
  // vars and of their channels.
  std::vector<std::string> channels_;
  // The packet being built.
  Packet packet_;
};

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END
