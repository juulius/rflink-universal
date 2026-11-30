#pragma once
// Boot-local migration diagnostics, not received-message or acquisition counts.
// Ordinary RX worker is sole writer of the local counters. Publish a coherent
// bounded copy periodically; HTTP never reads live worker-owned counters.
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace rflink::universal {
struct MigrationCounters {
  uint64_t fallback[7]={}; // 1..5 validation, 6 unavailable staging/detail
  uint64_t storage_failures=0,dispatches=0;
  uint64_t universal_saved=0,legacy_saved=0;
  uint64_t max_dispatch_us=0; // finalization plus compatibility save
  void note_dispatch(bool saved,uint64_t elapsed_us) {
    ++dispatches;
    if(saved)++universal_saved;else ++storage_failures;
    if(elapsed_us>max_dispatch_us)max_dispatch_us=elapsed_us;
  }
  void note_legacy_save(bool saved) {
    if(saved)++legacy_saved;else ++storage_failures;
  }
};
struct MigrationSnapshot {
  std::array<MigrationCounters,3> radios{};
  std::array<bool,3> applicable{};
  uint64_t observed_us=0;
  size_t metadata_bytes=0,pulse_workspace_bytes=0,system_reserve_bytes=0;
  unsigned detail_capacity_percent=0;
  bool valid=false;
};
class MigrationTelemetry {
  mutable std::mutex mutex_;
  MigrationSnapshot snapshot_{};
 public:
  // Do not wait for HTTP on the RX worker. Retry on the next publication.
  bool try_publish(const MigrationSnapshot& next) {
    std::unique_lock<std::mutex> lock(mutex_,std::try_to_lock);
    if(!lock.owns_lock())return false;
    snapshot_=next;return true;
  }
  MigrationSnapshot snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return snapshot_;
  }
};
} // namespace rflink::universal
