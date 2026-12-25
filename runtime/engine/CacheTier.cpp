#include "engine/CacheTier.hpp"

#include "AwakeClock.hpp"
#include "StderrLine.hpp"
#include "Supervision.hpp"
#include "engine/MemoryPlan.hpp"

namespace splash::engine {
namespace {

// How long a start serves on probation (supervision::kProbation).
constexpr auto kProbation = supervision::kProbation;

} // namespace

void PersistentTier::seal() noexcept {
  stopProbation();
  if (files_.directory) {
    for (const auto &file : files_.kv)
      file->seal();
    files_.states->seal();
  }
}

void PersistentTier::adopt(Cache &cache, const AdoptKv &adoptKv, const AdoptState &adoptState) {
  if (!files_.directory)
    return;
  CacheDirectory &directory = *files_.directory;
  if (!directory.coldReason().empty())
    logLine("Persistent cache emptied: ", directory.coldReason(), ".");
  std::vector<PersistedKv> blocks;
  for (size_t index = 0; index < files_.kv.size(); ++index) {
    const kv::Component part = kv::kAllComponents[index];
    for (const model::SlotRecord &record : files_.kv[index]->records())
      blocks.push_back({record.label,
                        [&adoptKv, record, part](std::shared_ptr<KvDiskSlot> into) {
                          return adoptKv(record, part, std::move(into));
                        },
                        part});
  }
  // The restore points the state file's records describe, those past the
  // end of a file cut short included, as it opened: finishAdoption() lets
  // go of its records.
  const std::optional<model::SlotFile::CutShort> &statesCut = files_.states->cutShort();
  const size_t points = files_.states->records().size() + (statesCut ? statesCut->cut : 0);
  std::vector<PersistedState> states;
  for (const model::SlotRecord &record : files_.states->records())
    states.push_back({record.label, [&adoptState, record](uint32_t tokens) {
                        return adoptState(record, tokens);
                      }});
  const CacheAdoption adoption = cache.adopt(std::move(blocks), std::move(states));
  for (const auto &file : files_.kv)
    file->finishAdoption();
  files_.states->finishAdoption();
  logLine("Persistent cache ", directory.path().string(), ": took back ", adoption.states,
          " restore points over ", adoption.blocks, " KV blocks (", adoption.bytes / kMiB,
          " MiB); left ", adoption.dropped, " copies behind.",
          directory.uncleanExit() ? " The last process did not stop cleanly." : "");
  // A file cut short, one line each: what was wrong, and what the start
  // took back of the restore points the state file's records describe.
  std::vector<const model::SlotFile *> files{files_.states.get()};
  for (const auto &file : files_.kv)
    files.push_back(file.get());
  for (const model::SlotFile *file : files)
    if (const std::optional<model::SlotFile::CutShort> &cut = file->cutShort())
      logLine("Persistent cache file ", cut->path, " is cut short: it ends at ", cut->fileBytes / kMiB,
              " MiB, and its records reach ", cut->reachBytes / kMiB, " MiB; ", cut->cut, " of its ", cut->records,
              " copies lay past its end and were left behind. The start took back ", adoption.states, " of the ",
              points, " restore points the records describe; requests recompute what the others held.");
}

void PersistentTier::beginServing() {
  CacheDirectory *directory = files_.directory.get();
  if (!directory)
    return;
  try {
    directory->beginServing();
  } catch (const std::exception &error) {
    logLine("Persistent cache cannot mark this process serving (", error.what(),
            "); the next start will not know how it ended.");
    return;
  }
  probation_ = std::thread([this, directory] {
    std::unique_lock lock(probationMutex_);
    if (probationWake_.wait_until(lock, AwakeClock::now() + kProbation,
                                  [this] { return probationStopped_; }))
      return;
    try {
      directory->endProbation();
    } catch (const std::exception &error) {
      logLine("Persistent cache probation did not end (", error.what(), ").");
    }
  });
}

void PersistentTier::engineFailed() noexcept {
  CacheDirectory *directory = files_.directory.get();
  if (!directory)
    return;
  // A probation that has not ended yet ends failed.
  stopProbation();
  try {
    directory->engineFailed();
  } catch (const std::exception &error) {
    logLine("Persistent cache cannot record the engine's failure (", error.what(), ").");
  }
}

void PersistentTier::stopProbation() noexcept {
  {
    std::lock_guard lock(probationMutex_);
    probationStopped_ = true;
  }
  probationWake_.notify_all();
  if (probation_.joinable())
    probation_.join();
}

bool PersistentTier::close(Cache &cache) {
  if (!files_.directory)
    return true;
  stopProbation();
  // Each file runs its operations in order, a freed slot's punch, which clears
  // its record, first; no copy goes, and no punch starts, past kDrain.
  const auto drainEnd = AwakeClock::now() + supervision::kDrain;
  cache.closePersistentTier(drainEnd);
  std::vector<std::shared_ptr<model::SlotFile::Operation>> kv;
  for (const auto &file : files_.kv) {
    file->seal(drainEnd);
    kv.push_back(file->synchronize({}));
  }
  const auto states = files_.states->synchronize({});
  bool kvSynchronized = true;
  for (const auto &operation : kv)
    kvSynchronized = operation->wait() && kvSynchronized;
  if (!states->wait() || !kvSynchronized)
    return false;
  try {
    files_.directory->close();
  } catch (const std::exception &) {
    return false;
  }
  return true;
}

} // namespace splash::engine
