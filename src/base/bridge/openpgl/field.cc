// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a guiding field calls Open PGL's C API.
//
// 1. Create sets the field's limit on κ to kKappaLimit, makes an Open PGL
//    device of eight lanes (kDeviceType), makes the field on it, and releases
//    the device at once. The field needs no device once it exists. A device
//    limits the threads of the whole process while it lives: it installs a
//    tbb::global_control, by a pointer that Open PGL keeps in one global. So
//    only one Create at a time makes a device, and the training then runs on
//    the process's threads, in the caller's arena.
// 2. Train checks the samples, converts them into Open PGL's, puts them in a
//    sample storage, and updates the field from it.
// 3. Export asks Open PGL for the size of the field, then copies it.
//
// Open PGL catches its own exceptions, prints them to the standard output, and
// returns 0 or nothing. So the bridge checks every case that Open PGL would
// refuse before it calls Open PGL. What it cannot check before, memory that
// runs out, it finds after: an update that fails does not count as an
// iteration.

#include "umbra/base/bridge/openpgl/field.h"

#include <openpgl/common.h>
#include <openpgl/config.h>
#include <openpgl/data.h>  // IWYU pragma: keep, for PGLSampleData, which samplestorage.h needs first.
#include <openpgl/device.h>
#include <openpgl/field.h>
#include <openpgl/samplestorage.h>
#include <openpgl/surfacefieldexport.h>
#include <openpgl/types.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <expected>
#include <format>
#include <mutex>
#include <span>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/handle_owner.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::bridge::openpgl {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The width of Open PGL's training, in lanes. The field that Open PGL trains
// depends on it, so every machine trains eight lanes wide. Open PGL is built
// with eight-lane kernels for both architectures
// (third_party/config/openpgl.cmake): AVX2 registers on amd64, and pairs of
// 128-bit NEON registers on arm64, whose own registers hold four lanes.
constexpr PGL_DEVICE_TYPE kDeviceType = PGL_DEVICE_TYPE_CPU_8;

// The distance that Open PGL is given for light from infinitely far: 1e6 m,
// the one that its own path storage gives the light of an environment
// (PathSegmentStorage::SetMaxDistance). Open PGL refuses a distance that is
// not finite, and one far larger, such as 1e20 m, rounds the weights of its
// lobes' distances to 0 and trains no lobe. At 1e6 m, the light's direction
// barely turns as the point moves within its region.
constexpr quantity::Meters<float> kFarDistance(1e6F);

static_assert(kKappaLimit == PGL_VMM_MAX_KAPPA,
              "the bridge's limit on kappa is Open PGL's default");

// The lock that serializes the devices that Create makes, whose
// tbb::global_control Open PGL keeps in one global.
std::mutex& DeviceMutex() {
  static std::mutex mutex;
  return mutex;
}

// Releases `storage`, Open PGL's.
void ReleaseStorage(PGLSampleStorage storage) {
  pglReleaseSampleStorage(storage);
}

// Owns a sample storage of Open PGL.
using StorageOwner =
    core::HandleOwner<PGLSampleStorage UMBRA_NULLABLE, &ReleaseStorage>;

// `point`, as Open PGL holds a point.
pgl_point3f PointOf(const math::Pointf<math::World>& point) {
  return {.x = point.x(), .y = point.y(), .z = point.z()};
}

// Whether every coordinate of `point` is finite.
bool IsFinite(const math::Pointf<math::World>& point) {
  return std::isfinite(point.x()) && std::isfinite(point.y()) &&
         std::isfinite(point.z());
}

// Why `sample` breaks a rule of Sample, or null when it keeps them all. Open
// PGL would print about such a sample, or learn a field that cannot be read.
const char* UMBRA_NULLABLE BrokenRuleOf(const Sample& sample) {
  if (!IsFinite(sample.position)) {
    return "its position is not finite";
  }
  if (!math::IsUnitLength(sample.direction.AsVector())) {
    return "its direction does not have unit length";
  }
  if (!std::isfinite(sample.light) || sample.light < 0) {
    return "its light is not finite and at least 0";
  }
  if (!std::isfinite(sample.density) || sample.density <= 0) {
    return "its density is not finite and above 0";
  }
  // NaN fails the comparison, so it is refused too. Infinity is light from
  // no surface, such as a dome's.
  if (!(sample.distance.Value() > 0)) {
    return "its distance is not above 0";
  }
  if (!std::isfinite(sample.light / sample.density)) {
    return "its light divided by its density is not finite";
  }
  return nullptr;
}

// `sample`, as Open PGL holds one. Open PGL's weight is the light divided by
// the density.
PGLSampleData SampleDataOf(const Sample& sample) {
  PGLSampleData data{};
  data.position = PointOf(sample.position);
  data.direction = {
      .x = sample.direction.x(),
      .y = sample.direction.y(),
      .z = sample.direction.z(),
  };
  data.weight = sample.light / sample.density;
  data.pdf = sample.density;
  // Open PGL takes the distance as a plain float, in the scene's meters.
  data.distance = std::isinf(sample.distance.Value()) ? kFarDistance.Value()
                                                      : sample.distance.Value();
  data.flags = 0;
  return data;
}

// The error of a training refused for `reason`.
Error Refused(ErrorCode code, std::string_view reason) {
  return {code, std::format("Open PGL: cannot train the field: {}", reason)};
}

// `samples`, as Open PGL holds them. Fails with kInvalidArgument when there is
// none, when one breaks a rule of Sample, or when none carries light.
std::expected<std::vector<PGLSampleData>, Error> SampleDataOf(
    std::span<const Sample> samples) {
  if (samples.empty()) {
    return std::unexpected(Refused(ErrorCode::kInvalidArgument, "no sample"));
  }
  std::vector<PGLSampleData> data;
  data.reserve(samples.size());
  bool carries_light = false;
  for (const Sample& sample : samples) {
    if (const char* broken = BrokenRuleOf(sample); broken != nullptr) {
      return std::unexpected(
          Refused(ErrorCode::kInvalidArgument,
                  std::format("sample {} of {}: {}", data.size(),
                              samples.size(), broken)));
    }
    carries_light = carries_light || sample.light > 0;
    data.push_back(SampleDataOf(sample));
  }
  if (!carries_light) {
    return std::unexpected(
        Refused(ErrorCode::kInvalidArgument, "no sample carries light"));
  }
  return data;
}

// Whether `bounds` holds at least one point, with finite corners.
bool IsBounds(const math::Boxf<math::World>& bounds) {
  const math::Pointf<math::World>& least = bounds.Min();
  const math::Pointf<math::World>& greatest = bounds.Max();
  return IsFinite(least) && IsFinite(greatest) && least.x() <= greatest.x() &&
         least.y() <= greatest.y() && least.z() <= greatest.z();
}

}  // namespace

void Field::Release(void* field) {
  pglReleaseField(static_cast<PGLField>(field));
}

std::expected<Field, Error> Field::Create(
    const math::Boxf<math::World>& bounds) {
  if (!IsBounds(bounds)) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              "Open PGL: the bounds of a field are empty or not finite"));
  }
  PGLFieldArguments arguments{};
  pglFieldArgumentsSetDefaults(arguments, PGL_SPATIAL_STRUCTURE_KDTREE,
                               PGL_DIRECTIONAL_DISTRIBUTION_PARALLAX_AWARE_VMM,
                               /*deterministic=*/true,
                               PGL_TREE_MAX_SAMPLE_PER_LEAF);
  static_cast<PGLVMMFactoryArguments*>(
      arguments.directionalDistributionArguments)
      ->maxKappa = kKappaLimit;
  PGLField field = nullptr;
  {
    const std::scoped_lock lock(DeviceMutex());
    auto* const device = pglNewDevice(kDeviceType, 0);
    if (device == nullptr) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable, "Open PGL: cannot create a device"));
    }
    field = pglDeviceNewField(device, arguments);
    pglReleaseDevice(device);
  }
  if (field == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable, "Open PGL: cannot create a field"));
  }
  pglFieldSetSceneBounds(field, {
                                    .lower = PointOf(bounds.Min()),
                                    .upper = PointOf(bounds.Max()),
                                });
  return Field(field);
}

std::expected<void, Error> Field::Train(std::span<const Sample> samples) {
  if (state_ == State::kBroken) {
    return std::unexpected(
        Refused(ErrorCode::kFailedPrecondition, "an earlier training failed"));
  }
  const auto data = SampleDataOf(samples);
  if (!data.has_value()) {
    return std::unexpected(data.error());
  }
  const StorageOwner storage(pglNewSampleStorage());
  if (storage.get() == nullptr) {
    return std::unexpected(
        Refused(ErrorCode::kResourceExhausted, "cannot store the samples"));
  }
  pglSampleStorageAddSamples(storage.get(), data->data(), data->size());
  auto* const field = static_cast<PGLField>(handle_.get());
  const std::size_t iteration = pglFieldGetIteration(field);
  pglFieldUpdate(field, storage.get());
  if (pglFieldGetIteration(field) == iteration) {
    state_ = State::kBroken;
    return std::unexpected(Refused(ErrorCode::kResourceExhausted,
                                   "Open PGL failed during the training"));
  }
  state_ = State::kTrained;
  return {};
}

RegionCount RegionsOf(std::span<const std::byte> exported) {
  if (exported.size() < sizeof(PGLSurfaceFieldHeader)) {
    return {};
  }
  std::array<std::byte, sizeof(PGLSurfaceFieldHeader)> raw{};
  std::ranges::copy(exported.first(raw.size()), raw.begin());
  return RegionCount(std::bit_cast<PGLSurfaceFieldHeader>(raw).numRegions);
}

std::expected<std::vector<std::byte>, Error> Field::Export() const {
  if (state_ != State::kTrained) {
    return std::unexpected(
        Error(ErrorCode::kFailedPrecondition,
              state_ == State::kUntrained
                  ? "Open PGL: cannot export a field that has learned nothing"
                  : "Open PGL: cannot export a field whose training failed"));
  }
  auto* const field = static_cast<PGLField>(handle_.get());
  const std::size_t size = pglFieldExportSurface(field, nullptr, 0);
  std::vector<std::byte> bytes(size);
  if (size == 0 ||
      pglFieldExportSurface(field, bytes.data(), bytes.size()) != size) {
    return std::unexpected(
        Error(ErrorCode::kInternal, "Open PGL: cannot export the field"));
  }
  return bytes;
}

}  // namespace umbra::base::bridge::openpgl
