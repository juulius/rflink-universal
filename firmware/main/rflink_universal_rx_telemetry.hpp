#pragma once
// Boot-local migration diagnostics, not received-message or acquisition counts.
// Ordinary RX worker is sole writer of the local counters. Publish a coherent
// bounded copy periodically; HTTP never reads live worker-owned counters.
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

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
// Presentation on HTTP only. All three rows use the same schema; an
// inactive alternate receive transport has null counters, not fake zeros.
inline std::string migration_snapshot_json(const MigrationSnapshot& s) {
  if(!s.valid)return "null";
  std::string json="{\"schema\":\"rflink-rx-migration-v1\",\"counter_scope\":\"boot\","
    "\"observed_us\":"+std::to_string(s.observed_us)+
    ",\"metadata_bytes\":"+std::to_string(s.metadata_bytes)+
    ",\"pulse_workspace_bytes\":"+std::to_string(s.pulse_workspace_bytes)+
    ",\"system_reserve_bytes\":"+std::to_string(s.system_reserve_bytes)+
    ",\"detail_capacity_percent\":"+std::to_string(s.detail_capacity_percent)+
    ",\"radios\":[";
  for(unsigned radio=0;radio<3;++radio){
    if(radio)json+=",";
    const auto& c=s.radios[radio];
    const bool applicable=s.applicable[radio];
    const auto number=[applicable](uint64_t n){return applicable?std::to_string(n):std::string("null");};
    json+="{\"radio_id\":"+std::to_string(radio)+
      ",\"applicable\":"+(applicable?"true":"false")+
      ",\"validated_dispatches\":"+number(c.dispatches)+
      ",\"universal_saved\":"+number(c.universal_saved)+
      ",\"legacy_saved\":"+number(c.legacy_saved)+
      ",\"storage_failures\":"+number(c.storage_failures)+
      ",\"max_dispatch_us\":"+(applicable && c.dispatches?number(c.max_dispatch_us):std::string("null"))+
      ",\"fallback\":{";
    static constexpr const char* names[]={"","missing_identity","invalid_raw",
      "conflicting_raw_metadata","invalid_source_coordinates","invalid_time_interval",
      "staging_or_detail_unavailable"};
    for(unsigned reason=1;reason<=6;++reason){
      if(reason>1)json+=",";
      json+="\""+std::string(names[reason])+"\":"+number(c.fallback[reason]);
    }
    json+="}}";
  }
  json+="]}";
  return json;
}
} // namespace rflink::universal
