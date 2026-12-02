#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace rflink::universal {
// Single boot-local retained-event identity rule. Device scope is external.
// Use the event sequence, never a decoder or hardware callback sequence.
inline size_t retained_identity(char* out,size_t capacity,uint32_t boot,
                                uint8_t radio,uint64_t event_sequence) {
  if(!out || !capacity || !boot || !event_sequence)return 0;
  const int n=std::snprintf(out,capacity,"retained-v1:%lu:%u:%llu",
    static_cast<unsigned long>(boot),unsigned(radio),
    static_cast<unsigned long long>(event_sequence));
  return n>0 && static_cast<size_t>(n)<capacity?static_cast<size_t>(n):0;
}
} // namespace rflink::universal
