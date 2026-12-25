#pragma once

// A target that is the storage of its own KV pages and lane states, as the
// resident NemoChonk one is: the spans of a page its slots hold, a lane's
// state as a slot holds it, the file its states copy to and read from, and
// the KV memory it hands its pages back through while its weights stay
// released. model::ResidentDecoder implements it; the engine's ResidentCache
// and its SSD tier read it as their one view of the target, and name none
// of the target's types (CONTRIBUTING.md, five layers).

#include "model/SlotFile.hpp"
#include "model/WeightMemory.hpp"
#include "ops/PagedKv.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace splash {

class CompositeState;

namespace model {

class ResidentStore : public kv::ExtentStorage {
public:
  // One page's bytes, and a page's spans in their order: what a slot's
  // payload holds (kv::SlotFormat's version 0).
  [[nodiscard]] virtual uint64_t pageSpanBytes() const noexcept = 0;
  [[nodiscard]] virtual std::vector<std::span<std::byte>> pageSpans(uint32_t page) const = 0;
  // A lane's state as a slot holds it (model::SlotFile), and its bytes.
  [[nodiscard]] virtual uint64_t stateBytes() const noexcept = 0;
  [[nodiscard]] virtual std::shared_ptr<const CompositeState> adoptState(const SlotRecord &record) const = 0;
  // Where a persistent tier's state slots live: the file the target writes
  // its states to and reads them from, or none.
  virtual void keepStatesIn(std::shared_ptr<SlotFile> file) noexcept = 0;
  // The target's K/V memory, which it hands its pages back through while
  // its weights stay released: the cache's own, or none.
  virtual void setKvMemory(WeightMemory *kv) noexcept = 0;
};

} // namespace model
} // namespace splash
