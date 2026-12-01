// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of the tev display (apps/umbra/tev.h): how long one
// TevDisplay::Update takes to send a product's whole data window to tev,
// and how much of the render's display period that leaves.
//
// While a product renders, the render pass merges the devices' films into
// the render buffers and shows them every 250 ms (kDisplayInterval in
// src/delegate/render_pass.cc), from a host thread of its own. Each Update
// builds one update-image packet of every channel of every var over the
// whole window, the half vars rounded to half first, and writes it to
// tev's socket: a copy of the render buffers through the CPU and the
// kernel. An update slower than the period delays the next merge and
// show; one far below it leaves the period to the merge.
//
// BM_TevUpdate sends a window of 1080p, 4K or 8K holding 1 var, the color,
// or the 5 of the Cornell box's product, the color, albedo, normal, depth
// and denoised color (examples/cornell_box.usda), every var half, as a
// product that authors no dataType. tev is stood in for by a local TCP sink:
// a thread of the case's own that accepts on the loopback and reads and
// drops every byte, so the case times the display's side, packing and
// sending, and the kernel's loopback, never tev's decoding. The display
// connects and creates the image before the timed loop. It reports the time
// per update, the pixels' bytes sent a second (4 per channel value), and
// `headroom`, the share of the 250 ms period an update leaves free, in
// percent: negative when the display cannot keep up.
//
// The quick suite sends 1080p; the full suite adds 4K and 8K
// (bench::FullSuite). A case whose buffers do not fit in half the
// available memory is skipped with a message.

#include <arpa/inet.h>
#include <benchmark/benchmark.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "fixtures/films.h"
#include "micro.h"
#include "tev.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/delegate/session.h"
#include "umbra/device/image.h"

namespace umbra::umbra {
namespace {

// How often the render pass shows a product: its display period.
constexpr std::chrono::duration<double> kDisplayPeriod =
    std::chrono::milliseconds(250);

// The vars of the Cornell box's product, in its order.
constexpr std::array<delegate::RenderVarSource, 5> kCornellVars = {
    delegate::RenderVarSource::kColor,
    delegate::RenderVarSource::kAlbedo,
    delegate::RenderVarSource::kNormal,
    delegate::RenderVarSource::kDepth,
    delegate::RenderVarSource::kDenoisedColor,
};

// The channels of a var of `source`, as the render settings give them.
std::uint32_t ChannelsOf(delegate::RenderVarSource source) {
  switch (source) {
    case delegate::RenderVarSource::kColor:
    case delegate::RenderVarSource::kDenoisedColor:
      return 4;
    case delegate::RenderVarSource::kDepth:
      return 1;
    default:
      return 3;
  }
}

// A stand-in for tev: listens on the loopback at a port of the kernel's
// choosing, accepts one connection and reads and drops every byte until
// it closes.
class Sink {
 public:
  Sink() {
    listener_ = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(address);
    // SAFETY: sockaddr_in is the IPv4 form of sockaddr, as bind and
    // getsockname take it.
    auto* const generic = reinterpret_cast<sockaddr*>(&address);
    if (bind(listener_, generic, size) != 0 || listen(listener_, 1) != 0 ||
        getsockname(listener_, generic, &size) != 0) {
      close(listener_);
      listener_ = -1;
      return;
    }
    port_ = ntohs(address.sin_port);
    reader_ = std::jthread([this] { Drain(); });
  }
  Sink(const Sink&) = delete;
  Sink& operator=(const Sink&) = delete;
  Sink(Sink&&) = delete;
  Sink& operator=(Sink&&) = delete;
  ~Sink() {
    Finish();
    if (listener_ >= 0) {
      close(listener_);
    }
  }

  // Whether it listens.
  [[nodiscard]] bool listening() const { return listener_ >= 0; }
  // The port it listens on.
  [[nodiscard]] std::uint16_t port() const { return port_; }

  // Waits for the reader, which ends once the display has closed its
  // connection, or at once when none came, and gives the bytes it read.
  std::uint64_t Finish() {
    if (reader_.joinable()) {
      // Wakes an accept still waiting: the display never connected.
      shutdown(listener_, SHUT_RDWR);
      reader_.join();
    }
    return received_;
  }

 private:
  // Accepts the display's connection and reads it to its end.
  void Drain() {
    const int connection = accept(listener_, nullptr, nullptr);
    if (connection < 0) {
      return;
    }
    std::vector<std::byte> buffer(std::size_t{1} << 20);
    for (;;) {
      const ssize_t read = recv(connection, buffer.data(), buffer.size(), 0);
      if (read <= 0) {
        break;
      }
      received_ += static_cast<std::uint64_t>(read);
    }
    close(connection);
  }

  // The listening socket; -1 when it could not listen.
  int listener_ = -1;
  // See port(); 0 when it does not listen.
  std::uint16_t port_ = 0;
  // The bytes read, written by the reader alone until Finish joins it.
  std::uint64_t received_ = 0;
  std::jthread reader_;
};

// Arguments: window height and vars (1 or 5).
void BM_TevUpdate(benchmark::State& state) {
  const auto height = static_cast<std::int32_t>(state.range(0));
  const std::int32_t width = height * 16 / 9;
  const auto var_count = static_cast<std::size_t>(state.range(1));
  const auto pixels =
      static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);

  delegate::RenderProduct product;
  product.file = "renders/bench/tev/beauty.exr";
  product.resolution = {width, height};
  product.window = {.x_min = 0, .y_min = 0, .x_end = width, .y_end = height};
  std::uint64_t values = 0;
  for (std::size_t index = 0; index < var_count; ++index) {
    const delegate::RenderVarSource source = kCornellVars.at(index);
    product.vars.push_back({
        .name = "var" + std::to_string(index),
        .source = source,
        .source_name = {},
        .type = delegate::ChannelType::kHalf,
        .channels = ChannelsOf(source),
    });
    values += pixels * ChannelsOf(source);
  }
  const std::uint64_t bytes = values * sizeof(float);
  if (!fixtures::Affordable(bytes * 2)) {
    state.SkipWithMessage(
        "its buffers do not fit in half the memory available");
    return;
  }
  // The render buffers, one per var, of values that are not all one half.
  std::vector<std::vector<float>> buffers;
  std::vector<delegate::RenderedVar> rendered;
  for (const delegate::RenderVar& var : product.vars) {
    std::vector<float>& buffer = buffers.emplace_back(pixels * var.channels);
    for (std::size_t index = 0; index < buffer.size(); ++index) {
      buffer[index] = 0.001F * static_cast<float>(index % 4096);
    }
  }
  for (std::size_t index = 0; index < var_count; ++index) {
    rendered.push_back({.var = &product.vars[index], .pixels = buffers[index]});
  }

  Sink sink;
  if (!sink.listening()) {
    state.SkipWithError("cannot listen on the loopback");
    return;
  }
  std::chrono::duration<double> loop{};
  {
    TevDisplay display({.host = "127.0.0.1", .port = sink.port()});
    display.Begin(product, rendered);
    // The first update grows the packet to its size, as the render's first
    // show does.
    display.Update(product.window);

    const auto start = std::chrono::steady_clock::now();
    for (auto _ : state) {
      display.Update(product.window);
    }
    loop = std::chrono::steady_clock::now() - start;
    display.End();
  }
  // A display that lost the sink stops sending without failing: the
  // updates it skipped would time nothing.
  const auto updates = static_cast<std::uint64_t>(state.iterations()) + 1;
  if (sink.Finish() < updates * bytes) {
    state.SkipWithError("the display stopped sending to the sink");
    return;
  }
  const double per_update =
      loop.count() / static_cast<double>(state.iterations());
  state.SetBytesProcessed(static_cast<std::int64_t>(bytes) *
                          state.iterations());
  state.counters["headroom"] =
      (1.0 - (per_update / kDisplayPeriod.count())) * 100.0;
}

BENCHMARK(BM_TevUpdate)
    ->Apply(bench::Micro)
    ->ArgNames({"height", "vars"})
    ->Unit(benchmark::kMillisecond)
    ->UseRealTime()
    ->Apply([](benchmark::Benchmark* benchmark) {
      std::vector<std::int64_t> heights = {fixtures::k1080p};
      if (bench::FullSuite()) {
        heights.push_back(fixtures::k4K);
        heights.push_back(fixtures::k8K);
      }
      for (const std::int64_t height : heights) {
        for (const std::int64_t vars : {1, 5}) {
          benchmark->Args({height, vars});
        }
      }
    });

}  // namespace
}  // namespace umbra::umbra
