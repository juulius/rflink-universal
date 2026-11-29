#pragma once
#include <cstdint>

namespace rflink {
struct RmtCaptureDescriptor {
  uint32_t index=0;
  uint32_t symbols=0;
};
// Metadata only; the caller owns the symbol arena and serializes metadata
// access using an ISR-safe lock. Unsigned positions wrap modulo 2^32;
// power-of-two arena size keeps physical index valid across counter wrap.
// The oldest descriptor stays pinned until the worker finishes copying.
template<uint32_t ArenaSymbols,uint32_t MaxSymbols,uint32_t Descriptors>
class RmtCaptureRing {
  static_assert(ArenaSymbols && !(ArenaSymbols&(ArenaSymbols-1)));
  static_assert(MaxSymbols && MaxSymbols<=ArenaSymbols/2);
  static_assert(Descriptors && !(Descriptors&(Descriptors-1)));
 public:
  void reset(){active_=0;head_=0;count_=0;}
  // Force ISR helpers into their IRAM_ATTR callers rather than generating
  // separate template COMDAT IRAM sections. Xtensa literal pools for the
  // latter can fail with l32r relocation errors at the final link.
  __attribute__((always_inline)) inline uint32_t active_index() const{return active_&(ArenaSymbols-1);}
  uint32_t pending() const{return count_;}
  uint32_t used_symbols() const{return count_?active_+MaxSymbols-positions_[head_]:MaxSymbols;}
  uint32_t peak_symbols() const{return peak_symbols_;}
  uint32_t peak_pending() const{return peak_pending_;}
  __attribute__((always_inline)) inline bool commit(uint32_t symbols){
    if(!symbols || symbols>MaxSymbols || count_==Descriptors)return false;
    uint32_t candidate=active_+symbols;
    const uint32_t physical=candidate&(ArenaSymbols-1);
    if(physical+MaxSymbols>ArenaSymbols)candidate+=ArenaSymbols-physical;
    const uint32_t oldest=count_?positions_[head_]:active_;
    if(candidate+MaxSymbols-oldest>ArenaSymbols)return false;
    const uint32_t tail=(head_+count_)&(Descriptors-1);
    positions_[tail]=active_;
    lengths_[tail]=symbols;
    ++count_;
    active_=candidate;
    const uint32_t used=active_+MaxSymbols-oldest;
    if(used>peak_symbols_)peak_symbols_=used;
    if(count_>peak_pending_)peak_pending_=count_;
    return true;
  }
  bool peek(RmtCaptureDescriptor& out) const{
    if(!count_)return false;
    out.index=positions_[head_]&(ArenaSymbols-1);
    out.symbols=lengths_[head_];
    return true;
  }
  void release_front(){
    if(!count_)return;
    head_=(head_+1)&(Descriptors-1);
    --count_;
  }
 private:
  uint32_t active_=0,head_=0,count_=0;
  uint32_t peak_symbols_=MaxSymbols,peak_pending_=0;
  uint32_t positions_[Descriptors]{};
  uint32_t lengths_[Descriptors]{};
};
} // namespace rflink
