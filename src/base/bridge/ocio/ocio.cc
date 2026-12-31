// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the OpenColorIO bridge logs, loads the config and converts colors. See
// include/umbra/base/bridge/ocio/ocio.h for what a color space, a display and a
// view are.
//
// OpenColorIO converts with a processor: the steps from one color space to
// another, worked out once and then applied to any number of colors.
//
// How colors convert into ACEScg:
// 1. Check that the numbers are whole RGB triples.
// 2. Find the source color space and ACEScg in the current config, by name or
//    alias.
// 3. Ask the config for the processor from one space to the other, and take the
//    form of it that runs on the CPU. It decodes the values, weighs them, and
//    adapts the white. The config builds the processor once and keeps it.
// 4. Apply the processor in place to the triples. OpenColorIO takes them as an
//    image one row high, with one pixel per triple.
//
// A conversion to a display takes steps 2 to 4. It finds ACEScg and the
// display's view, and its processor runs from ACEScg through that view.

#include "umbra/base/bridge/ocio/ocio.h"

#include <OpenColorIO/OpenColorABI.h>
#include <OpenColorIO/OpenColorIO.h>
#include <OpenColorIO/OpenColorTypes.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"

namespace umbra::base::bridge::ocio {
namespace {

namespace colorio = OCIO_NAMESPACE;

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::diagnostic::LogComponent;
using ::umbra::base::diagnostic::LogLevel;

// The built-in config umbra uses when $OCIO is unset or empty. It is the CG
// config (see ocio.h) that docs/adr/0007-spectral-rendering-from-acescg.md
// names. umbra names it explicitly, so the config does not depend on what
// ocio://default resolves to.
constexpr const char* kDefaultConfig = "ocio://cg-config-latest";

// The reference color space, by its name in the configs. See ocio.h.
constexpr const char* kReferenceSpace = "ACEScg";

// A prefix OpenColorIO puts on its messages, with the level it stands for.
struct Prefix {
  // The prefix, with the space that follows it.
  std::string_view text;
  // umbra's level for a message with that prefix.
  LogLevel level;
};

// The prefixes of OpenColorIO's levels. OpenColorIO's info messages are
// details of its work, so umbra logs them as debug.
constexpr auto kPrefixes = std::to_array<Prefix>({
    {.text = "[OpenColorIO Error]: ", .level = LogLevel::kError},
    {.text = "[OpenColorIO Warning]: ", .level = LogLevel::kWarning},
    {.text = "[OpenColorIO Info]: ", .level = LogLevel::kDebug},
    {.text = "[OpenColorIO Debug]: ", .level = LogLevel::kDebug},
});

// OpenColorIO's logging function. Each call is one line, with its level in a
// prefix. umbra drops the prefix and logs the rest at the prefix's level. A
// line with no known prefix logs as debug.
void LogFromOcio(const char* const message) {
  std::string_view text(message);
  LogLevel level = LogLevel::kDebug;
  for (const Prefix& prefix : kPrefixes) {
    if (text.starts_with(prefix.text)) {
      text.remove_prefix(prefix.text.size());
      level = prefix.level;
      break;
    }
  }
  diagnostic::Log(level, LogComponent::kOcio, text);
}

// OpenColorIO's level for the ocio component's threshold: debug when the
// component logs debug, warning otherwise. OpenColorIO has no error level of
// its own. Its errors come with its warnings.
colorio::LoggingLevel OcioLoggingLevel() {
  if (diagnostic::IsLogEnabled(LogComponent::kOcio, LogLevel::kDebug)) {
    return colorio::LOGGING_LEVEL_DEBUG;
  }
  return colorio::LOGGING_LEVEL_WARNING;
}

// Whether $OCIO names a config: it is set and not empty.
bool IsOcioSet() {
  return colorio::IsEnvVariablePresent("OCIO") &&
         !std::string_view(colorio::GetEnvVariable("OCIO")).empty();
}

// The config $OCIO names, or the built-in CG config without $OCIO. Throws
// when OpenColorIO cannot load it.
colorio::ConstConfigRcPtr LoadConfig() {
  if (IsOcioSet()) {
    return colorio::Config::CreateFromEnv();
  }
  return colorio::Config::CreateFromBuiltinConfig(kDefaultConfig);
}

// The color space that `name` names or aliases in `config`. Fails with
// kNotFound, naming the config, when there is no such color space.
std::expected<colorio::ConstColorSpaceRcPtr, Error> FindColorSpace(
    const colorio::Config& config, std::string_view name) {
  colorio::ConstColorSpaceRcPtr space =
      config.getColorSpace(std::string(name).c_str());
  if (space == nullptr) {
    return std::unexpected(Error(
        ErrorCode::kNotFound,
        std::format("OpenColorIO: the config '{}' has no color space '{}'",
                    config.getName(), name)));
  }
  return space;
}

// Checks that `config` has the display `display` and its view `view`. Fails
// with kNotFound otherwise, naming both and the config.
std::expected<void, Error> FindDisplayView(const colorio::Config& config,
                                           std::string_view display,
                                           std::string_view view) {
  const std::string display_name(display);
  const int views = config.getNumViews(display_name.c_str());
  for (int index = 0; index < views; ++index) {
    if (std::string_view(config.getView(display_name.c_str(), index)) == view) {
      return {};
    }
  }
  return std::unexpected(Error(
      ErrorCode::kNotFound,
      std::format("OpenColorIO: the config '{}' has no display '{}' with a "
                  "view '{}'",
                  config.getName(), display, view)));
}

}  // namespace

std::expected<void, Error> Initialize() {
  colorio::SetLoggingFunction(LogFromOcio);
  colorio::SetLoggingLevel(OcioLoggingLevel());
  try {
    const colorio::ConstConfigRcPtr config = LoadConfig();
    config->validate();
    colorio::SetCurrentConfig(config);
    UMBRA_LOG_DEBUG(kOcio, "OpenColorIO {}, config '{}'", colorio::GetVersion(),
                    config->getName());
  } catch (const std::exception& error) {
    return std::unexpected(Error(
        ErrorCode::kUnavailable,
        std::format("OpenColorIO: cannot load the config: {}", error.what())));
  }
  return {};
}

std::expected<ConfigText, Error> CurrentConfig() {
  try {
    const colorio::ConstConfigRcPtr config = colorio::GetCurrentConfig();
    std::ostringstream text;
    config->serialize(text);
    return ConfigText{
        .source = IsOcioSet() ? std::string(colorio::GetEnvVariable("OCIO"))
                              : std::string(kDefaultConfig),
        .text = std::move(text).str(),
    };
  } catch (const std::exception& error) {
    return std::unexpected(Error(ErrorCode::kUnavailable,
                                 std::format("OpenColorIO: {}", error.what())));
  }
}

std::expected<std::string, Error> ColorSpaceName(std::string_view name) {
  try {
    const colorio::ConstConfigRcPtr config = colorio::GetCurrentConfig();
    return FindColorSpace(*config, name)
        .transform([](const colorio::ConstColorSpaceRcPtr& space) {
          return std::string(space->getName());
        });
  } catch (const std::exception& error) {
    return std::unexpected(Error(ErrorCode::kUnavailable,
                                 std::format("OpenColorIO: {}", error.what())));
  }
}

std::expected<void, Error> ConvertToAcescg(std::string_view color_space,
                                           std::span<float> rgb) {
  if (rgb.size() % 3 != 0) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("{} numbers are not RGB triples", rgb.size())));
  }
  try {
    const colorio::ConstConfigRcPtr config = colorio::GetCurrentConfig();
    const auto source = FindColorSpace(*config, color_space);
    if (!source.has_value()) {
      return std::unexpected(source.error());
    }
    const auto reference = FindColorSpace(*config, kReferenceSpace);
    if (!reference.has_value()) {
      return std::unexpected(reference.error());
    }
    if (rgb.empty()) {
      return {};
    }
    // The config caches its processors: asking again is cheap.
    const colorio::ConstCPUProcessorRcPtr processor =
        config->getProcessor(*source, *reference)->getDefaultCPUProcessor();
    // The triples are packed RGB: one channel after another, with no
    // alpha.
    const colorio::PackedImageDesc image(
        rgb.data(), static_cast<std::int64_t>(rgb.size() / 3), 1, 3);
    processor->apply(image);
  } catch (const std::exception& error) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("OpenColorIO: cannot convert '{}' into {}: {}",
                          color_space, kReferenceSpace, error.what())));
  }
  return {};
}

// OpenColorIO reads the pixels as packed RGB. Each pixel is three floats and
// nothing else.
static_assert(sizeof(std::array<float, 3>) == 3 * sizeof(float));

std::expected<void, Error> ConvertToDisplay(
    std::string_view display, std::string_view view,
    std::span<std::array<float, 3>> pixels) {
  try {
    const colorio::ConstConfigRcPtr config = colorio::GetCurrentConfig();
    if (auto reference = FindColorSpace(*config, kReferenceSpace);
        !reference.has_value()) {
      return std::unexpected(reference.error());
    }
    if (auto found = FindDisplayView(*config, display, view);
        !found.has_value()) {
      return found;
    }
    if (pixels.empty()) {
      return {};
    }
    const colorio::DisplayViewTransformRcPtr transform =
        colorio::DisplayViewTransform::Create();
    transform->setSrc(kReferenceSpace);
    transform->setDisplay(std::string(display).c_str());
    transform->setView(std::string(view).c_str());
    // The config caches its processors: asking again is cheap.
    const colorio::ConstCPUProcessorRcPtr processor =
        config->getProcessor(transform)->getDefaultCPUProcessor();
    // The pixels are packed RGB, as an image one row high.
    const colorio::PackedImageDesc image(
        pixels.data(), static_cast<std::int64_t>(pixels.size()), 1, 3);
    processor->apply(image);
  } catch (const std::exception& error) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("OpenColorIO: cannot convert {} to the display '{}' "
                          "through the view '{}': {}",
                          kReferenceSpace, display, view, error.what())));
  }
  return {};
}

}  // namespace umbra::base::bridge::ocio
