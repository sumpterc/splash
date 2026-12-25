#pragma once

// The SSD cache tier's files and its persistent life, as a start hands them
// to the engine's caches: what a start opened (DiskTier, opened by
// engine::openDiskTier), the files of a persistent tier's directory
// (PersistentCacheFiles) and the tier that takes a start's copies back and
// keeps them for the next process (PersistentTier). Engine assembly opens
// the files from the command line's choices; the caches own them from there.

#include "engine/Cache.hpp"
#include "engine/CacheDirectory.hpp"
#include "engine/DiskSpace.hpp"

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace splash::engine {

// A persistent cache tier's directory, and the files of its KV copies, one
// for each component of a block (kv::Component), base first, and of its
// states there.
struct PersistentCacheFiles final {
  std::unique_ptr<CacheDirectory> directory;
  std::vector<std::shared_ptr<model::SlotFile>> kv;
  std::shared_ptr<model::SlotFile> states;
};

// A persistent tier from its files' opening to its end: what a start takes
// back, the marks a serving process leaves in its directory, and the close
// that keeps its copies for the next one. Without a directory every call does
// nothing.
class PersistentTier final {
public:
  using AdoptKv = std::function<std::shared_ptr<KvDiskSlot>(const model::SlotRecord &record, kv::Component part,
                                                            std::shared_ptr<KvDiskSlot> into)>;
  using AdoptState =
      std::function<std::shared_ptr<const CompositeState>(const model::SlotRecord &record, uint32_t tokens)>;

  explicit PersistentTier(PersistentCacheFiles files) noexcept : files_(std::move(files)) {}
  ~PersistentTier() { seal(); }
  PersistentTier(const PersistentTier &) = delete;
  PersistentTier &operator=(const PersistentTier &) = delete;

  // Takes back the restore points the last process left (Cache::adopt) and
  // opens the files for this one.
  void adopt(Cache &cache, const AdoptKv &adoptKv, const AdoptState &adoptState);
  // The process serves, on probation for its first minute; its engine
  // failed; and its clean stop (RuntimeResources's calls of these names).
  void beginServing();
  void engineFailed() noexcept;
  [[nodiscard]] bool close(Cache &cache);
  // However the process ends, before its cache goes: the copies the cache
  // lets go of stay for the next process.
  void seal() noexcept;

private:
  void stopProbation() noexcept;

  PersistentCacheFiles files_;
  // Ends a probation once it has lasted, unless the process stops first.
  std::thread probation_;
  std::mutex probationMutex_;
  std::condition_variable probationWake_;
  bool probationStopped_ = false;
};

// The SSD cache tier as a start opens its files (openDiskTier): its budget,
// its state and KV files, a persistent tier's directory, and its volume's
// measure; none of them when it is off, and no KV file when that alone
// could not be made.
struct DiskTier final {
  std::shared_ptr<model::DiskBudget> budget;
  std::shared_ptr<model::SlotFile> states;
  std::vector<std::shared_ptr<model::SlotFile>> kv;
  PersistentCacheFiles persistent;
  std::unique_ptr<DiskSpace> space;
  // Why it is off though it had a quota (its "SSD cache off" line).
  std::string offReason;
};

} // namespace splash::engine
