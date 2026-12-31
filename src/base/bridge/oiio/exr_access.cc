// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the parts of the OpenImageIO bridge open an OpenEXR file and set the
// attributes of its header. src/base/bridge/oiio/exr_access.h says what they
// share.

#include "exr_access.h"

#include <OpenImageIO/imageio.h>
#include <OpenImageIO/nsversions.h>

#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <variant>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"

namespace umbra::base::bridge::oiio {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// Sets the attribute `name` of `spec` to `value`. A string or an int goes
// in as OIIO takes it. A double is stored as a double explicitly, since
// OIIO would take it as a float.
template <typename Value>
void SetAttribute(OIIO::ImageSpec& spec, std::string_view name,
                  const Value& value) {
  if constexpr (std::is_same_v<Value, double>) {
    spec.attribute(name, OIIO::TypeDesc::DOUBLE, &value);
  } else {
    spec.attribute(name, value);
  }
}

}  // namespace

Error CannotRead(std::string_view file, std::string_view reason) {
  return {ErrorCode::kUnavailable,
          std::format("cannot read '{}': {}", file, reason)};
}

std::expected<std::unique_ptr<OIIO::ImageInput>, Error> OpenExr(
    std::string_view file) {
  std::error_code error;
  if (!std::filesystem::exists(std::filesystem::path(file), error)) {
    return std::unexpected(
        Error(ErrorCode::kNotFound, std::format("'{}' does not exist", file)));
  }
  std::unique_ptr<OIIO::ImageInput> input = OIIO::ImageInput::create("openexr");
  if (input == nullptr) {
    return std::unexpected(CannotRead(file, OIIO::geterror()));
  }
  OIIO::ImageSpec spec;
  if (!input->open(std::string(file), spec)) {
    return std::unexpected(CannotRead(file, input->geterror()));
  }
  return input;
}

void SetAttributes(OIIO::ImageSpec& spec,
                   std::span<const ExrAttribute> attributes) {
  for (const ExrAttribute& attribute : attributes) {
    std::visit(
        [&spec, &attribute](const auto& value) {
          SetAttribute(spec, attribute.name, value);
        },
        attribute.value);
  }
}

}  // namespace umbra::base::bridge::oiio
