// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device keeps the light samples of a learning phase
// (include/umbra/contract/pass/learning.h) as it traces the paths of a small
// image.
//
// Each path keeps a record of each of its first
// contract::pass::kMostSampledBounces bounces, and its light samples come from
// the records once it has ended
// (include/umbra/render/backend/integrator/light_samples.h explains how).
//
// The records of a thread's paths lie in a buffer of the thread's own, which
// the device allocates before the render, and which the thread's path buffer
// points at during a learning render (PathBuffer::records). The stages keep
// them as they go: stage 3 starts the record of a bounce after which the path
// goes on, stage 2 ends it as it traces the next ray, and stage 5 turns the
// records into light samples. A path keeps no record past
// kMostSampledBounces. So the samples of a path do not depend on the thread
// that traced it, or on the number of threads, and nothing is dropped by the
// order in which the threads finish.
//
// Where the samples go. The output of a learning render is one array, with
// room for every sample that the render may keep. The device allocates it
// before the render. Each image tile has places of its own in the array: one
// for each sample that its paths may keep, kMostSampledBounces for each path.
// The places of an image tile follow those of the image tile numbered before
// it.
//
// oneTBB hands each thread a few consecutive image tiles at a time
// (src/device/cpu/render.cc). While the thread traces them, their places are
// the thread's own, and no other thread writes there:
//
//   image tiles   │   0    │   1    │   2    │   3    │   4    │
//   output        │■■■■■■■■■■■■■■············│■■■■■■■■■········│
//                 └── the places of thread A ┴ and of thread B ┘
//                  ■ a sample kept   · a place left empty
//
// A thread fills its places from the first one, and keeps in its own records
// where the next sample goes. When it has traced its image tiles, it notes
// the places that it filled, in a list of its own. So no two threads write
// one variable as they trace. The threads do write one array, each at its own
// places, and the places of two threads may share a cache line where they
// meet. docs/adr/0086-nothing-on-the-hot-path-waits.md allows that, as it
// allows the film's planes. After the render, the device copies the places
// that every thread filled, one thread after another, and leaves the empty
// places out.

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "paths.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/render/backend/integrator/light_samples.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// A place in the output of a learning render: the position of a light sample
// in the output's array, from 0.
using SamplePlace = base::quantity::Index<contract::pass::Light>;

// What one thread of a learning render keeps. `bounces` and `recorded` are
// the records of the paths of its wave. `free` and `kept` say where its
// samples lie in the render's output (LearningOutput).
struct BounceRecords {
  // The records of each path, by bounce.
  std::array<std::array<render::backend::integrator::BounceRecord,
                        contract::pass::kMostSampledBounces>,
             kPathsPerWave>
      bounces{};
  // How many records each path holds.
  std::array<std::uint8_t, kPathsPerWave> recorded{};
  // The thread's own places in the output that hold no sample yet. The
  // thread's next sample goes to the first of them. Before the thread traces
  // the image tiles that oneTBB hands it, the device sets it to all the
  // places of those image tiles.
  std::span<contract::pass::LightSample> free;
  // The places that the thread has filled in the render: one entry for each
  // time that oneTBB handed it image tiles, in the order in which it traced
  // them. The device empties the list before the render, and gives it room
  // for one entry per image tile, the most that a thread may add. So a thread
  // adds to it without allocating.
  std::vector<std::span<const contract::pass::LightSample>> kept;
};

// Where the threads of a learning render put their samples: an array that
// has room for every sample that the render may keep, in which each image
// tile has places of its own (see the file's description).
struct LearningOutput {
  // The samples. The places of an image tile follow those of the image tile
  // numbered before it.
  std::span<contract::pass::LightSample> samples;
  // The first place of each image tile in `samples`, by the image tile's
  // number, and after them the place after the last image tile's. An image
  // tile has a place for every sample that its paths may keep
  // (render::backend::integrator::LightSampleRoom).
  std::vector<SamplePlace> first_places;
};

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
