#include "engine/ResidentCache.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace splash::engine {

ResidentPages::ResidentPages(const model::ResidentStore &decoder)
    : target(decoder), held{decoder.pageSpanBytes()} {}

std::vector<std::span<const std::byte>> ResidentPageFormat::transferSpans(const ResidentPages &pages,
                                                                          std::span<const uint32_t> block,
                                                                          kv::Component) const {
  const auto spans = pages.target.pageSpans(block.front());
  return {spans.begin(), spans.end()};
}

void ResidentPageFormat::scatterPage(std::span<const std::byte> payload, const ResidentPages &pages,
                                     std::span<const uint32_t> block, kv::Component) const {
  if (payload.size() != layout_.pageBytes) throw std::invalid_argument("a KV slot's payload has another size");
  for (const auto span : pages.target.pageSpans(block.front())) {
    std::copy_n(payload.begin(), span.size(), span.begin());
    payload = payload.subspan(span.size());
  }
}

ResidentCache::ResidentCache(model::ResidentStore &target, std::shared_ptr<model::SsdReaders> readers, DiskTier disk,
                             uint32_t cacheHistorySpacingTokens)
    : target_(target), pages_(target), disk_(std::move(disk)),
      persistent_(std::move(disk_.persistent)),
      tier_(disk_.kv.empty() ? nullptr
                             : std::make_unique<Tier>(pages_, ResidentPageFormat(pages_.layout()), disk_.kv,
                                                      std::move(readers))),
      pool_(target, target.pageCount()), cache_(pool_, tier_.get(), disk_.budget) {
  target_.keepStatesIn(disk_.states);
  cache_.sparseHistory(cacheHistorySpacingTokens);
  if (DiskSpace *space = disk_.space.get())
    cache_.setDiskMeasure([space] { space->measure(); }, [space] { return space->fullReportWaits(); });
  if (!disk_.offReason.empty()) cache_.setDiskOff(disk_.offReason);
  persistent_.adopt(
      cache_,
      [this](const model::SlotRecord &record, kv::Component part, std::shared_ptr<KvDiskSlot> into) {
        return tier_->adopt(record, part, std::move(into));
      },
      [this](const model::SlotRecord &record, uint32_t) { return target_.adoptState(record); });
  target_.setKvMemory(&kvMemory_);
}

ResidentCache::~ResidentCache() {
  persistent_.seal();
  target_.setKvMemory(nullptr);
  target_.keepStatesIn(nullptr);
}

void ResidentCache::KvMemory::release() {
  cache_.setWantedChains({});
  const uint64_t bytes = pool_.allocatedBytes();
  if (!bytes) return;
  VictimQuery query;
  query.need.bytes = query.lackingBytes = bytes;
  query.rights.units = query.rights.inUse = query.rights.waitsForWrites = true;
  query.rights.certainReuse = TakeRights::CertainReuse::All;
  query.rights.reserves = TakeRights::Reserves::NextExtent;
  while (const auto victim = cache_.peek(query, nullptr))
    if (!cache_.take(query, *victim).gave()) break;
  static_cast<void>(cache_.releaseEmptyExtents(false));
}

bool ResidentCache::drainReleased() {
  if (!kvMemory_.released()) kvMemory_.release();
  return !kvMemory_.released() && (cache_.writesInFlight() || cache_.transfersInFlight());
}

bool ResidentCache::KvMemory::restore(const metal::AllocationAdmission &) {
  // The target admits the memory itself (model::ResidentStore::allocateExtent).
  const metal::AllocationResult restored = pool_.fillRunway(kv::PageForm::Full);
  if (!restored)
    throw metal::MetalAllocationError(
        "unable to restore KV history: " + std::string(metal::allocationFailureName(restored.failure)),
        restored.failure);
  return true;
}

} // namespace splash::engine
