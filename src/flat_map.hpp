#pragma once

// An open-addressing hash map from 64-bit keys, for the lookups of a hot loop: one probe of a
// flat array instead of the node and the bucket a std::unordered_map chases (a cache miss or
// two each), and no allocation before the first insert.

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace regfx {

/// Any key but UINT64_MAX. A pointer to a value is good until the next insert or erase: the
/// table grows by rehashing and closes the gap of an erased entry by moving the ones after it.
template<class Value>
class FlatMap64 {
public:
  auto find(uint64_t key) -> Value* {
    if (slots_.empty()) return nullptr;
    const uint64_t stored = store(key);
    for (size_t i = home(stored);; i = next(i)) {
      if (slots_[i].key == stored) return &slots_[i].value;
      if (slots_[i].key == EMPTY) return nullptr;
    }
  }

  /// The value of `key`, value-initialized if it is new.
  auto insert(uint64_t key) -> Value& {
    if ((count_ + 1) * 4 > slots_.size() * 3) {
      grow();
    }
    const uint64_t stored = store(key);
    size_t i = home(stored);
    for (; slots_[i].key != EMPTY; i = next(i)) {
      if (slots_[i].key == stored) return slots_[i].value;
    }
    slots_[i].key = stored;
    slots_[i].value = Value {};
    count_++;
    return slots_[i].value;
  }

  void erase(uint64_t key) {
    if (slots_.empty()) return;
    const uint64_t stored = store(key);
    size_t hole = home(stored);
    for (; slots_[hole].key != stored; hole = next(hole)) {
      if (slots_[hole].key == EMPTY) return;
    }
    slots_[hole].key = EMPTY;
    count_--;
    // Every entry after the gap that would not be found past it any more moves into it.
    for (size_t i = next(hole); slots_[i].key != EMPTY; i = next(i)) {
      const size_t distance_home = (i - home(slots_[i].key)) & mask();
      const size_t distance_hole = (i - hole) & mask();
      if (distance_home >= distance_hole) {
        slots_[hole] = std::move(slots_[i]);
        slots_[i].key = EMPTY;
        hole = i;
      }
    }
  }

  /// Empties the map and keeps its room.
  void clear() {
    for (Slot& slot : slots_) {
      slot.key = EMPTY;
    }
    count_ = 0;
  }

  auto size() const -> size_t { return count_; }

private:
  static constexpr uint64_t EMPTY = 0;
  static constexpr size_t FIRST_CAPACITY = 64;

  struct Slot {
    uint64_t key = EMPTY; // the key + 1
    Value value {};
  };

  static auto store(uint64_t key) -> uint64_t {
    assert(key != UINT64_MAX);
    // (UINT64_MAX would be stored as EMPTY: in a release build it shares the slot of
    // UINT64_MAX - 1 instead of corrupting the table.)
    return key == UINT64_MAX ? key : key + 1;
  }
  auto mask() const -> size_t { return slots_.size() - 1; }
  auto next(size_t i) const -> size_t { return (i + 1) & mask(); }
  /// Fibonacci hashing: glyph ids and code points are dense, the high bits of the product are not.
  auto home(uint64_t stored) const -> size_t {
    return static_cast<size_t>((stored * 0x9E3779B97F4A7C15ull) >> 32) & mask();
  }

  void grow() {
    std::vector<Slot> old = std::move(slots_);
    slots_.assign(old.empty() ? FIRST_CAPACITY : old.size() * 2, Slot {});
    for (Slot& slot : old) {
      if (slot.key == EMPTY) continue;
      size_t i = home(slot.key);
      while (slots_[i].key != EMPTY) {
        i = next(i);
      }
      slots_[i] = std::move(slot);
    }
  }

  std::vector<Slot> slots_; // a power of two in size
  size_t count_ = 0;
};

} // namespace regfx
