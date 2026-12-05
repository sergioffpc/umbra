// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The display that shows the products in tev, the HDR image viewer, while
// they render: one image per product per frame, named after its file and
// sized to its data window, with the channels of its OpenEXR file, sent over
// tev's TCP protocol whole, every few hundred milliseconds, as its noise
// clears.
//
// The display is umbra's interface for showing render products while they
// render (include/umbra/render/display.h): the coordinator calls it each
// time it has folded a partial film of the product it shows
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
// Sample passes are described in include/umbra/device/pass_counter.h, the data
// window in include/umbra/device/image.h, render vars in
// include/umbra/render/render_vars.h.

#ifndef UMBRA_APPS_UMBRA_TEV_H_
#define UMBRA_APPS_UMBRA_TEV_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/image.h"
#include "umbra/render/display.h"
#include "umbra/render/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// The longest a display waits on tev, to connect or for room to send.
inline constexpr int kTevTimeoutMs = 1000;

// Where tev listens.
struct TevAddress {
  // A host name or a numeric IPv4 or IPv6 address, resolved when the display
  // connects; an IPv6 address is kept without the brackets a tev URL puts it
  // in.
  std::string host = "127.0.0.1";
  // The TCP port, from 1 to 65535; 14158 is tev's default.
  std::uint16_t port = 14158;
};

// The address of --display's `text`: "tev", tev on the loopback at its
// default port, or a URL, "tev://<host>[:<port>]", whose host and port
// parse as a URL's authority does (RFC 3986, section 3.2), an IPv6 host in
// brackets, "tev://[::1]:14158", and its scheme in any case, as a URL's is.
// Fails with kInvalidArgument, naming both
// forms, for another display or scheme, a host after "tev:" without "//",
// a URL with a user, path, query or fragment, a missing host, an IPv6 host
// without brackets, or a port that is not a number from 1 to 65535.
[[nodiscard]] std::expected<TevAddress, core::Error> ParseDisplay(
    std::string_view text);

// The types of tev's packets that umbra sends, with tev's numbers for them.
enum class PacketType : std::uint8_t {
  // Creates an image of a name, a size and channel names.
  kCreateImage = 4,
  // Sets a rectangle of an image's channels, with each channel's offset and
  // stride into the packet's float values, so that interleaved channels go
  // as they are.
  kUpdateImageV3 = 6,
};

// A packet of tev's protocol, built in place: its size, its own included,
// then its type and its fields, little-endian, each string followed by a
// NUL.
class Packet {
 public:
  // Starts a packet of `type`, dropping the one built.
  void Start(PacketType type);
  // Appends `value`'s bytes as they lie in memory, little-endian on the
  // only hosts umbra builds for.
  template <typename T>
  void Put(const T& value) {
    const auto bytes = std::as_bytes(std::span(&value, 1));
    bytes_.insert(bytes_.end(), bytes.begin(), bytes.end());
  }
  // Makes room for `bytes` more bytes, so that appending them grows the
  // packet at most once. The room is kept by the next Start, so a packet no
  // larger than one built before is built without growing, and it grows at
  // least twofold, so that packets that grow a little each time seldom do.
  void Reserve(std::size_t bytes);
  // Appends the bytes of `values`.
  void PutFloats(std::span<const float> values);
  // Appends the bytes of `values`, each rounded to the nearest half, ties to
  // even, and sent back as a float, so that tev shows what an OpenEXR file
  // of half channels holds. It costs about a copy of the bytes.
  void PutHalves(std::span<const float> values);
  // Appends `text` and a NUL.
  void PutString(std::string_view text);
  // Writes its size, and gives its bytes, valid until the next Start.
  [[nodiscard]] std::span<const std::byte> Seal() UMBRA_LIFETIMEBOUND;

 private:
  // The values PutHalves rounds at a time: 16 KiB of floats, which stay in
  // the first-level cache between their rounding and their append.
  static constexpr std::size_t kHalfBlock = 4096;

  // The packet so far, from its 4-byte size (0 until Seal writes it) on.
  std::vector<std::byte> bytes_;
  // Where PutHalves rounds a block of values before appending it; its
  // contents mean nothing between calls.
  std::array<float, kHalfBlock> halves_{};
};

// Shows the products in the tev at an address. It connects as the first
// product begins; when it cannot, or the connection drops or stalls for
// kTevTimeoutMs, it warns once and shows nothing more. It never waits longer
// than kTevTimeoutMs on tev.
class TevDisplay final : public render::Display {
 public:
  // A display for the tev at `address`; it connects only at the first Begin.
  explicit TevDisplay(TevAddress address);
  TevDisplay(const TevDisplay&) = delete;
  TevDisplay& operator=(const TevDisplay&) = delete;
  TevDisplay(TevDisplay&&) = delete;
  TevDisplay& operator=(TevDisplay&&) = delete;
  // Closes the connection, if open.
  ~TevDisplay() override;

  // Creates the product's image in tev, sized to its data window, with a
  // channel "<var>.<channel>" for every named channel of every var.
  void Begin(const render::RenderProduct& product,
             std::span<const render::RenderedVar> vars) override;
  // Sends the pixels of `region` of every var to the product's image.
  void Update(const device::PixelWindow& region) override;
  // Forgets the product, whose pixels are no longer valid; keeps the
  // connection for the next one.
  void End() override;

 private:
  // Whether it connected, has yet to, or gave up.
  enum class Connection : std::uint8_t { kNotTried, kOpen, kClosed };

  // Connects, the first time it is called: warns when it cannot.
  void ConnectOnce();
  // Sends the packet built; when it cannot, warns and closes.
  void Send();
  // Closes the connection, for good.
  void Close();
  // Appends to the packet where each channel's values of `region` are.
  void PutLayout(const device::PixelWindow& region);
  // Appends to the packet the values of `var` over `region`.
  void PutPixels(const render::RenderedVar& var,
                 const device::PixelWindow& region);

  // Where tev listens, also named in warnings.
  TevAddress address_;
  // Never returns to kNotTried: a display tries to connect once per render.
  Connection connection_ = Connection::kNotTried;
  // The socket, while the connection is open.
  int socket_ = -1;
  // The product shown, between Begin and End; null outside them.
  const render::RenderProduct* UMBRA_NULLABLE product_ = nullptr;
  // Its vars, whose pixels the render owns and keeps valid until End.
  std::span<const render::RenderedVar> vars_;
  // The names of the channels shown, "<var>.<channel>", in the order of the
  // vars and of their channels.
  std::vector<std::string> channels_;
  // The packet being built.
  Packet packet_;
};

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_TEV_H_
