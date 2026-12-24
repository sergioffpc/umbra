// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the film carry finds the films that take the memory of a finished product
// frame. See include/umbra/contract/film/film_carry.h.
//
// For each product, the carry keeps two things: the films of the latest product
// frame to begin, and the memory that waits for the next one.
//
// 1. Begin records its films as the latest. They take the memory that waits,
//    device by device. Memory for more devices than there are films is freed.
// 2. End takes the memory out of its films. Then it looks at the latest films:
//    a. If they are other films, a later product frame has begun. Those films
//       take the memory.
//    b. If they are its own films, no later one has begun. The memory waits,
//       unless Keep said that the next frame lacks the product. Then it is
//       freed.
// 3. Keep frees the memory that waits for the products beyond its number.

#include "umbra/contract/film/film_carry.h"

#include <cstddef>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/host_film.h"

namespace umbra::contract::film {
namespace {

// Has each of `films` reuse the memory of `storage` at its place. Memory
// beyond the films is freed.
void ReuseEach(std::span<HostFilm> films, std::vector<FilmStorage>& storage) {
  for (std::size_t device = 0; device < films.size() && device < storage.size();
       ++device) {
    films.subspan(device, 1).front().Reuse(std::move(storage.at(device)));
  }
  storage.clear();
}

}  // namespace

void FilmCarry::Begin(base::quantity::ProductIndex product,
                      std::span<HostFilm> films) {
  const std::scoped_lock lock(mutex_);
  Carried& carried = Of(product);
  carried.latest = films;
  ReuseEach(films, carried.waiting);
}

void FilmCarry::End(base::quantity::ProductIndex product,
                    std::span<HostFilm> films) {
  const std::scoped_lock lock(mutex_);
  Carried& carried = Of(product);
  std::vector<FilmStorage> released;
  released.reserve(films.size());
  for (HostFilm& film : films) {
    released.push_back(film.Release());
  }
  if (carried.latest.data() != films.data() && !carried.latest.empty()) {
    ReuseEach(carried.latest, released);
    return;
  }
  carried.latest = {};
  if (!kept_.has_value() || product.Position() < kept_->Value()) {
    carried.waiting = std::move(released);
  }
}

void FilmCarry::Keep(base::quantity::ProductCount products) {
  const std::scoped_lock lock(mutex_);
  kept_ = products;
  for (std::size_t index = products.Value(); index < products_.size();
       ++index) {
    products_.at(index).waiting.clear();
  }
}

FilmCarry::Carried& FilmCarry::Of(base::quantity::ProductIndex product) {
  if (products_.size() <= product.Position()) {
    products_.resize(product.Position() + 1);
  }
  return products_.at(product.Position());
}

}  // namespace umbra::contract::film
