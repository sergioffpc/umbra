// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the plan of `umbra denoise` is made. include/umbra/denoise/denoise_plan.h
// says what it decides.
//
// 1. List the products: those of the settings, or the implicit product. Each
//    has the name that --exclude-product gives it: its productName, or the name
//    of the implicit product's files.
// 2. Check that every name of --exclude-product is among them.
// 3. Leave out the products that --exclude-product names, and those without a
//    color var. Refuse the others that lack a var of the albedo or the normal,
//    all in one error. CheckDenoiseProducts stops here, before any file is
//    read.
// 4. Find the frames of each other product in the run directories.
// 5. Read the header of each frame. Within --frames, note what it lacks of
//    the color, the albedo and the normal. Skip it when it has the
//    umbraDenoise layer, unless --overwrite. Note whether its run has its
//    checkpoint. A frame that is not planned and holds the layer of the other
//    kind of device is noted too.
// 6. Refuse the products whose frames lack a layer, all in one error, so that
//    the user sees every product at once. Then refuse, the same way, the
//    products that the plan would leave with frames of both kinds.

#include "umbra/denoise/denoise_plan.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/word_list.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/product/render_vars.h"
#include "umbra/coordinator/directory/frames.h"
#include "umbra/coordinator/directory/product_frames.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/denoise/denoise.h"

namespace umbra::denoise {
namespace {

// No var of a run takes the layer's name, since a run refuses such names.
static_assert(contract::product::IsReservedVarName(kDenoiseLayer));

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::quantity::FrameCount;
using ::umbra::base::quantity::TimeCode;
using ::umbra::contract::metric::DeviceKind;
using ::umbra::contract::product::RenderVarSource;
using ::umbra::coordinator::directory::FramedProduct;

// The layers of a product's vars that a denoise reads, each none when the
// product has no such var.
struct VarLayers {
  // The first var of the color.
  std::optional<std::string> color;
  // The first var of the albedo.
  std::optional<std::string> albedo;
  // The first var of the normal.
  std::optional<std::string> normal;
};

// A product, as the plan sees it.
struct Product {
  // The product, as its frames are searched for. Its name names it in
  // messages.
  FramedProduct framed;
  // The name by which --exclude-product leaves it out.
  std::string exclusion;
  // The layers of its vars.
  VarLayers layers;
};

// The layers of `vars`: the first of each source that a denoise reads.
VarLayers LayersOf(std::span<const contract::product::PlannedVar> vars) {
  VarLayers layers;
  const auto take = [](std::optional<std::string>& layer,
                       const contract::product::PlannedVar& var) {
    if (!layer.has_value()) {
      layer = var.name;
    }
  };
  for (const contract::product::PlannedVar& var : vars) {
    if (var.source == RenderVarSource::kColor) {
      take(layers.color, var);
    } else if (var.source == RenderVarSource::kAlbedo) {
      take(layers.albedo, var);
    } else if (var.source == RenderVarSource::kNormal) {
      take(layers.normal, var);
    }
  }
  return layers;
}

// The products of `request`, in the settings' order. Settings without a
// product have the implicit one, whose one layer is the color, "color".
std::vector<Product> ProductsOf(const DenoiseRequest& request) {
  std::vector<Product> products;
  if (request.products.empty()) {
    products.push_back({
        .framed = coordinator::directory::ImplicitFramedProduct(request.scene),
        .exclusion = ImplicitProductName(request.scene),
        .layers = {.color = "color", .albedo = {}, .normal = {}},
    });
  }
  for (const contract::product::PlannedProduct& product : request.products) {
    products.push_back({
        .framed = coordinator::directory::SearchedProductOf(product),
        .exclusion = product.name,
        .layers = LayersOf(product.vars),
    });
  }
  return products;
}

// `names`, each quoted, as a sentence lists them: "'a', 'b' and 'c'".
std::string QuotedList(std::span<const std::string> names) {
  std::vector<std::string> quoted;
  quoted.reserve(names.size());
  for (const std::string& name : names) {
    quoted.push_back(std::format("'{}'", name));
  }
  return base::diagnostic::WordList(quoted);
}

// Checks that each name of `excluded` names one of `products`, of the
// settings' directory `settings`. Fails with kInvalidArgument, naming the
// first that does not, and the names that would.
std::expected<void, Error> CheckExcluded(
    std::span<const Product> products,
    std::span<const std::string_view> excluded,
    const std::filesystem::path& settings) {
  std::vector<std::string> names;
  names.reserve(products.size());
  for (const Product& product : products) {
    names.push_back(product.exclusion);
  }
  for (const std::string_view name : excluded) {
    if (!std::ranges::contains(names, name)) {
      return std::unexpected(Error(
          ErrorCode::kInvalidArgument,
          std::format("denoise: --exclude-product='{}' names no product of "
                      "the settings of '{}'; it takes a productName, one of {}",
                      name, settings.string(), QuotedList(names))));
    }
  }
  return {};
}

// Whether `time_code` lies within `frames`, both ends included. Every frame
// does without --frames. The frame of the default time has no time code, and
// lies within no range.
bool IsWithin(const std::optional<coordinator::directory::FrameRange>& frames,
              std::optional<TimeCode> time_code) {
  if (!frames.has_value()) {
    return true;
  }
  return time_code.has_value() && *time_code >= frames->start &&
         *time_code <= frames->end;
}

// A layer that a denoise reads.
enum class Input : std::uint8_t {
  // The noisy color.
  kColor,
  // The albedo of the first hit.
  kAlbedo,
  // The normal of the first hit.
  kNormal,
};

// The name of `input`, as an error names what a frame lacks.
std::string_view NameOf(Input input) {
  switch (input) {
    case Input::kColor:
      return "color";
    case Input::kAlbedo:
      return "albedo";
    case Input::kNormal:
      break;
  }
  return "normal";
}

// A product whose frames lack a layer that a denoise reads.
struct LackingProduct {
  // The product as messages name it.
  std::string product;
  // The name by which --exclude-product leaves it out.
  std::string exclusion;
  // What its frames lack, in the order of Input.
  std::vector<Input> lacks;
  // The first frame that lacks any.
  std::filesystem::path first;
  // The frames that lack any.
  FrameCount frames;
};

// What the frame with `header` lacks of `layers`, in the order of Input. A var
// that the product does not have is lacking in every frame.
std::vector<Input> LacksOf(const VarLayers& layers,
                           const base::bridge::oiio::ExrHeader& header) {
  const auto has = [&header](const std::optional<std::string>& layer) {
    return layer.has_value() &&
           std::ranges::contains(header.layers, *layer,
                                 &base::bridge::oiio::ExrHeaderLayer::name);
  };
  std::vector<Input> lacks;
  if (!has(layers.color)) {
    lacks.push_back(Input::kColor);
  }
  if (!has(layers.albedo)) {
    lacks.push_back(Input::kAlbedo);
  }
  if (!has(layers.normal)) {
    lacks.push_back(Input::kNormal);
  }
  return lacks;
}

// Notes in `noted`, of the frame's product, that the frame `file` lacks
// `lacks`.
void NoteLacking(const std::filesystem::path& file,
                 std::span<const Input> lacks, LackingProduct& noted) {
  if (noted.frames == FrameCount()) {
    noted.first = file;
  }
  for (const Input lack : lacks) {
    if (!std::ranges::contains(noted.lacks, lack)) {
      noted.lacks.push_back(lack);
    }
  }
  std::ranges::sort(noted.lacks);
  noted.frames += FrameCount(1);
}

// `inputs` named as a sentence lists them: "normal", "albedo and normal",
// "color, albedo and normal".
std::string Joined(std::span<const Input> inputs) {
  std::vector<std::string_view> names;
  names.reserve(inputs.size());
  for (const Input input : inputs) {
    names.push_back(NameOf(input));
  }
  return base::diagnostic::WordList(names);
}

// The usage error for the products `lacking`, whose frames lack a layer.
Error Lacking(std::span<const LackingProduct> lacking) {
  std::string products;
  for (const LackingProduct& product : lacking) {
    products += std::format(
        "{}{} lacks the {} in {} {}, the first '{}': render it with the "
        "missing vars, or leave it out with --exclude-product='{}'",
        products.empty() ? "" : "; ", product.product, Joined(product.lacks),
        product.frames.Value(),
        product.frames == FrameCount(1) ? "frame" : "frames",
        product.first.string(), product.exclusion);
  }
  return {ErrorCode::kInvalidArgument,
          std::format("denoise: a denoise reads the color, the albedo and the "
                      "normal of each frame, and {}",
                      products)};
}

// Whether --exclude-product of `request` leaves out `product`.
bool IsExcluded(const DenoiseRequest& request, const Product& product) {
  return std::ranges::contains(request.excluded, product.exclusion);
}

// What the vars of `layers` lack of the albedo and the normal, in the order of
// Input. A product with a color var has its color.
std::vector<Input> VarsLacking(const VarLayers& layers) {
  std::vector<Input> lacks;
  if (!layers.albedo.has_value()) {
    lacks.push_back(Input::kAlbedo);
  }
  if (!layers.normal.has_value()) {
    lacks.push_back(Input::kNormal);
  }
  return lacks;
}

// Checks `products`, those of `request`, before any frame is read: that
// --exclude-product names each, and that each product that is not left out and
// has a color var has a var of the albedo and of the normal. Fails with
// kInvalidArgument, naming every product that lacks a var.
std::expected<void, Error> CheckProducts(const DenoiseRequest& request,
                                         std::span<const Product> products) {
  if (auto checked =
          CheckExcluded(products, request.excluded, request.settings);
      !checked.has_value()) {
    return checked;
  }
  std::string lacking;
  for (const Product& product : products) {
    if (IsExcluded(request, product) || !product.layers.color.has_value()) {
      continue;
    }
    const std::vector<Input> lacks = VarsLacking(product.layers);
    if (lacks.empty()) {
      continue;
    }
    lacking += std::format(
        "{}{} has no var of the {}: render it with the missing vars, or leave "
        "it out with --exclude-product='{}'",
        lacking.empty() ? "" : "; ", product.framed.name, Joined(lacks),
        product.exclusion);
  }
  if (lacking.empty()) {
    return {};
  }
  return std::unexpected(
      Error(ErrorCode::kInvalidArgument,
            std::format("denoise: a denoise reads the color, the albedo and "
                        "the normal of each frame, and {}",
                        lacking)));
}

// Whether `run`, the run of a frame at `time_code`, holds the frame's
// checkpoint, and so has not finished it.
FrameState StateOf(std::span<const coordinator::directory::FoundRun> runs,
                   const std::filesystem::path& run,
                   std::optional<TimeCode> time_code) {
  const auto found = std::ranges::find(
      runs, run, &coordinator::directory::FoundRun::directory);
  if (found == runs.end()) {
    return FrameState::kFinished;
  }
  const std::filesystem::path checkpoint =
      run / coordinator::directory::CheckpointFileName(time_code);
  return std::ranges::contains(found->checkpoints, checkpoint)
             ? FrameState::kUnfinished
             : FrameState::kFinished;
}

// The format of the layer `name` of `header`.
base::bridge::oiio::ChannelFormat FormatOf(
    const base::bridge::oiio::ExrHeader& header, std::string_view name) {
  const auto layer = std::ranges::find(
      header.layers, name, &base::bridge::oiio::ExrHeaderLayer::name);
  return layer == header.layers.end() ? base::bridge::oiio::ChannelFormat::kHalf
                                      : layer->format;
}

// The layers that a frame's denoise reads, out of `layers`, which LacksOf has
// found to hold them all.
DenoiseLayers LayersOfFrame(const VarLayers& layers) {
  return {
      .color = layers.color.value_or(""),
      .albedo = layers.albedo.value_or(""),
      .normal = layers.normal.value_or(""),
  };
}

// A product whose frames the plan would leave denoised on two kinds of
// device.
struct MixedProduct {
  // The product as messages name it.
  std::string product;
  // The kind of the frames that the plan keeps.
  DeviceKind kind = DeviceKind::kCpu;
  // The first frame that the plan keeps of that kind.
  std::filesystem::path first;
  // The frames that the plan keeps of that kind.
  FrameCount frames;
};

// The kind of device that denoised the frame of `header`: the one that its
// attribute kDenoiseDeviceAttribute names, when it has the umbraDenoise
// layer. None for a frame without the layer, or with no such attribute.
std::optional<DeviceKind> DenoisedKindOf(
    const base::bridge::oiio::ExrHeader& header) {
  if (!std::ranges::contains(header.layers, kDenoiseLayer,
                             &base::bridge::oiio::ExrHeaderLayer::name)) {
    return std::nullopt;
  }
  const auto attribute =
      std::ranges::find(header.attributes, kDenoiseDeviceAttribute,
                        &base::bridge::oiio::ExrReadAttribute::name);
  if (attribute == header.attributes.end()) {
    return std::nullopt;
  }
  const auto* const name = std::get_if<std::string>(&attribute->value);
  return name == nullptr ? std::nullopt
                         : contract::metric::DeviceKindOfName(*name);
}

// The usage error for the products `mixed`, which the plan would leave with
// frames of two kinds of device. A denoise on `device` is what is asked.
Error Mixed(std::span<const MixedProduct> mixed, DeviceKind device) {
  std::string products;
  for (const MixedProduct& product : mixed) {
    products += std::format(
        "{}{} has {} {} denoised on the {}, the first '{}': denoise it on the "
        "{} too, with --devices=all,{}, or denoise all its frames again on the "
        "{}, with --overwrite and without a --frames that leaves some out",
        products.empty() ? "" : "; ", product.product, product.frames.Value(),
        product.frames == FrameCount(1) ? "frame" : "frames",
        contract::metric::DeviceKindLabel(product.kind), product.first.string(),
        contract::metric::DeviceKindLabel(product.kind),
        contract::metric::DeviceKindName(product.kind),
        contract::metric::DeviceKindLabel(device));
  }
  return {ErrorCode::kInvalidArgument,
          std::format("denoise: the CPU and the GPU need not denoise a frame "
                      "alike, so a product's frames are denoised on one kind "
                      "of device, and {}",
                      products)};
}

// What the plan of a request gathers as it goes.
struct Planning {
  // The plan so far.
  DenoisePlan plan;
  // The products whose frames lack a layer.
  std::vector<LackingProduct> lacking;
  // What the frames of the product being planned lack.
  LackingProduct product;
  // The products that the plan would leave with frames of two kinds.
  std::vector<MixedProduct> mixed;
  // The frames of the product being planned that the plan keeps, and that
  // hold the layer of the other kind.
  MixedProduct other_kind;
};

// Plans the frame `frame` of `product`, whose file's header is `header`, into
// `planning`.
void PlanFrame(const DenoiseRequest& request, const Product& product,
               const coordinator::directory::FrameToDenoise& frame,
               const base::bridge::oiio::ExrHeader& header,
               Planning& planning) {
  const std::vector<Input> lacks = LacksOf(product.layers, header);
  if (!lacks.empty()) {
    NoteLacking(frame.file, lacks, planning.product);
    return;
  }
  if (request.overwrite == Overwrite::kSkip &&
      std::ranges::contains(header.layers, kDenoiseLayer,
                            &base::bridge::oiio::ExrHeaderLayer::name)) {
    planning.plan.skipped += FrameCount(1);
    return;
  }
  planning.plan.frames.push_back({
      .product = product.framed.name,
      .file = frame.file,
      .layers = LayersOfFrame(product.layers),
      .format = FormatOf(header, product.layers.color.value_or("")),
      .state = StateOf(request.runs, frame.run, header.time_code),
      .time_code = header.time_code,
  });
}

// The frames of `missing`, not on disk, that lie within `frames`.
FrameCount MissingWithin(
    const std::optional<coordinator::directory::FrameRange>& frames,
    std::span<const std::optional<TimeCode>> missing) {
  FrameCount within;
  for (const std::optional<TimeCode> time_code : missing) {
    if (IsWithin(frames, time_code)) {
      within += FrameCount(1);
    }
  }
  return within;
}

// Notes in `planning` the frame `file`, of `header`, which the plan keeps as it
// is, when it holds the layer of a kind other than `device`.
void NoteKept(const std::filesystem::path& file,
              const base::bridge::oiio::ExrHeader& header, DeviceKind device,
              Planning& planning) {
  const std::optional<DeviceKind> kind = DenoisedKindOf(header);
  if (!kind.has_value() || *kind == device) {
    return;
  }
  if (planning.other_kind.frames == FrameCount()) {
    planning.other_kind.first = file;
  }
  planning.other_kind.kind = *kind;
  planning.other_kind.frames += FrameCount(1);
}

// Plans `frames`, the frames of `product` on disk, into `planning`. A frame
// whose file has gone since it was found counts as not found. Fails with
// kUnavailable when a header cannot be read.
std::expected<void, Error> PlanFrames(
    const DenoiseRequest& request, const Product& product,
    std::span<const coordinator::directory::FrameToDenoise> frames,
    Planning& planning) {
  for (const coordinator::directory::FrameToDenoise& frame : frames) {
    const auto header = base::bridge::oiio::ReadExrHeader(frame.file.string());
    if (!header.has_value() && header.error().code() == ErrorCode::kNotFound) {
      planning.plan.not_found += FrameCount(1);
      continue;
    }
    if (!header.has_value()) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable,
                std::format("denoise: {}", header.error().message())));
    }
    const std::size_t planned = planning.plan.frames.size();
    if (IsWithin(request.frames, header->time_code)) {
      PlanFrame(request, product, frame, *header, planning);
    }
    if (planning.plan.frames.size() == planned) {
      NoteKept(frame.file, *header, request.device, planning);
    }
  }
  return {};
}

// Plans the frames of `product` into `planning`. Fails as PlanDenoise does.
std::expected<void, Error> PlanProduct(const DenoiseRequest& request,
                                       const Product& product,
                                       Planning& planning) {
  const auto found = coordinator::directory::FindFramesToDenoise(
      product.framed, request.settings, request.runs);
  if (!found.has_value()) {
    return std::unexpected(found.error());
  }
  planning.plan.not_found += MissingWithin(request.frames, found->missing);
  planning.product = {
      .product = product.framed.name,
      .exclusion = product.exclusion,
      .lacks = {},
      .first = {},
      .frames = FrameCount(),
  };
  planning.other_kind = {
      .product = product.framed.name,
      .kind = DeviceKind::kCpu,
      .first = {},
      .frames = FrameCount(),
  };
  const std::size_t before = planning.plan.frames.size();
  if (auto planned = PlanFrames(request, product, found->frames, planning);
      !planned.has_value()) {
    return planned;
  }
  if (planning.product.frames > FrameCount()) {
    planning.lacking.push_back(std::move(planning.product));
  }
  if (planning.plan.frames.size() > before &&
      planning.other_kind.frames > FrameCount()) {
    planning.mixed.push_back(std::move(planning.other_kind));
  }
  return {};
}

}  // namespace

std::string ImplicitProductName(std::string_view scene) {
  return coordinator::directory::ImplicitFramedProduct(scene).pattern;
}

std::expected<void, Error> CheckDenoiseProducts(const DenoiseRequest& request) {
  return CheckProducts(request, ProductsOf(request));
}

std::expected<DenoisePlan, Error> PlanDenoise(const DenoiseRequest& request) {
  const std::vector<Product> products = ProductsOf(request);
  if (auto checked = CheckProducts(request, products); !checked.has_value()) {
    return std::unexpected(checked.error());
  }
  Planning planning;
  planning.plan.settings = request.settings;
  for (const Product& product : products) {
    if (IsExcluded(request, product)) {
      planning.plan.left_out.push_back({
          .product = product.framed.name,
          .reason = LeftOutReason::kExcluded,
      });
      continue;
    }
    if (!product.layers.color.has_value()) {
      planning.plan.left_out.push_back({
          .product = product.framed.name,
          .reason = LeftOutReason::kWithoutColor,
      });
      continue;
    }
    if (auto planned = PlanProduct(request, product, planning);
        !planned.has_value()) {
      return std::unexpected(planned.error());
    }
  }
  if (!planning.lacking.empty()) {
    return std::unexpected(Lacking(planning.lacking));
  }
  if (!planning.mixed.empty()) {
    return std::unexpected(Mixed(planning.mixed, request.device));
  }
  return std::move(planning.plan);
}

}  // namespace umbra::denoise
