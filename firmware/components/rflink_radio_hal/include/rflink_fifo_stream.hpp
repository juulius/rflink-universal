#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <algorithm>

namespace rflink {
// Offsets are relative to an epoch. No decoder may join across epochs.
// This object is owned by a single RX worker; the manager serializes
// start/stop/poll/pop and publishes copies of stats to other tasks.
enum class FifoStreamFault : uint8_t {
  none, status_io, fifo_io, overflow, invalid_count, rx_state
};
struct FifoStreamStats {
  uint64_t bytes_read=0, bytes_popped=0, dropped_bytes=0, discarded_bytes=0;
  uint32_t chunks=0, gaps=0, overflows=0, io_errors=0, unstable_status=0;
  uint32_t slow_status_pairs=0, queue_drops=0;
  uint32_t epoch=0, pending_bytes=0, peak_bytes=0;
  uint64_t max_poll_gap_us=0, max_service_us=0;
  uint64_t worker_wakeups=0, worker_coalesced_wakeups=0;
  FifoStreamFault fault=FifoStreamFault::none;
  bool listening=false;
};
struct FifoStreamChunk {
  uint32_t epoch=0;
  uint64_t offset=0;
  size_t size=0;
  bool carrier_sample=false; // GPIO level near SPI read, not a byte-level RF timestamp.
  std::array<uint8_t,32> bytes{};
};

// Variable-sized contiguous runs share a byte arena. Retain older bytes
// under backpressure; start a new epoch before accepting any later bytes.
// A separate descriptor bound limits pathological gaps without allocation.
template<size_t Capacity=16384,size_t Runs=32>
class FifoStreamBuffer {
  static_assert(Capacity>=32 && Runs>0);
  struct Run {uint32_t epoch;uint64_t offset;size_t size;bool carrier_sample;};
 public:
  void boundary(){++epoch_; offset_=0;}
  uint32_t epoch() const{return epoch_;}
  uint64_t next_offset()const{return offset_;}
  size_t used() const{return used_;}
  bool append(const uint8_t* data,size_t n,bool carrier_sample=false){
    if(!data || !n || n>32 || n>Capacity-used_)return false;
    const size_t last=(head_+count_+Runs-1)%Runs;
    const bool merge=count_ && runs_[last].epoch==epoch_ &&
      runs_[last].offset+runs_[last].size==offset_ && runs_[last].carrier_sample==carrier_sample;
    if(!merge && count_==Runs)return false;
    const size_t first=std::min(n,Capacity-write_);
    std::memcpy(bytes_.data()+write_,data,first);
    if(n>first)std::memcpy(bytes_.data(),data+first,n-first);
    write_=(write_+n)%Capacity;used_+=n;
    if(merge)runs_[last].size+=n;
    else {runs_[(head_+count_)%Runs]={epoch_,offset_,n,carrier_sample};++count_;}
    offset_+=n;
    return true;
  }
  bool pop(FifoStreamChunk& out){
    if(!count_)return false;
    Run& r=runs_[head_];
    const size_t n=std::min(r.size,out.bytes.size());
    out.epoch=r.epoch;out.offset=r.offset;out.size=n;out.carrier_sample=r.carrier_sample;
    const size_t first=std::min(n,Capacity-read_);
    std::memcpy(out.bytes.data(),bytes_.data()+read_,first);
    if(n>first)std::memcpy(out.bytes.data()+first,bytes_.data(),n-first);
    read_=(read_+n)%Capacity;used_-=n;r.size-=n;r.offset+=n;
    if(!r.size){head_=(head_+1)%Runs;--count_;}
    return true;
  }
 private:
  std::array<uint8_t,Capacity> bytes_{};
  std::array<Run,Runs> runs_{};
  size_t read_=0,write_=0,used_=0,head_=0,count_=0;
  uint32_t epoch_=0;
  uint64_t offset_=0;
};

// IO supplies monotonic now_us(), read_count(uint8_t&), read_state(uint8_t&)
// and read_bytes(uint8_t*,size_t), returning bool for successful transfers.
// No SPI, GPIO, timing or protocol assumptions leak into the byte buffer.
template<class IO,size_t Capacity=16384,size_t Runs=32>
class FifoStreamPump {
 public:
  explicit FifoStreamPump(IO& io):io_(io){}
  // Call only after verified modem RX. Retained previous epochs may still
  // be drained; a restart cannot silently join their partial telegrams.
  void start(){boundary();s_.listening=true;s_.fault=FifoStreamFault::none;last_poll_=0;have_poll_=false;}
  void stop(){if(s_.listening)boundary();s_.listening=false;}
  FifoStreamStats stats() const{return s_;}
  uint64_t next_offset()const{return buffer_.next_offset();}
  bool pop(FifoStreamChunk& out){
    if(!buffer_.pop(out))return false;
    s_.bytes_popped+=out.size;occupancy();return true;
  }
  void poll(){
    if(!s_.listening)return;
    const uint64_t begin=io_.now_us();
    if(have_poll_ && begin>=last_poll_)s_.max_poll_gap_us=std::max(s_.max_poll_gap_us,begin-last_poll_);
    last_poll_=begin;have_poll_=true;
    service();
    const uint64_t end=io_.now_us();
    if(end>=begin)s_.max_service_us=std::max(s_.max_service_us,end-begin);
  }
 private:
  // At nominal 38.4 kbit/s an RF byte takes ~208 us. TI requires
  // consecutive RXBYTES reads at >= twice the RF byte arrival rate.
  static constexpr uint64_t kMaxPairUs=104;
  static constexpr unsigned kMaxStatusReads=8;
  static constexpr unsigned kMaxBursts=2;
  void occupancy(){
    s_.pending_bytes=static_cast<uint32_t>(buffer_.used());
    s_.peak_bytes=std::max(s_.peak_bytes,s_.pending_bytes);
  }
  void boundary(){buffer_.boundary();s_.epoch=buffer_.epoch();++s_.gaps;}
  void fail(FifoStreamFault f){
    s_.fault=f;s_.listening=false;boundary();
    if(f==FifoStreamFault::overflow)++s_.overflows;
    if(f==FifoStreamFault::status_io || f==FifoStreamFault::fifo_io)++s_.io_errors;
  }
  bool check_count(uint8_t n){
    if(n&0x80){fail(FifoStreamFault::overflow);return false;}
    if(n>64){fail(FifoStreamFault::invalid_count);return false;}
    return true;
  }
  bool check_state(){
    uint8_t state=0;
    if(!io_.read_state(state)){fail(FifoStreamFault::status_io);return false;}
    if((state&0x1f)==0x11){fail(FifoStreamFault::overflow);return false;}
    if((state&0x1f)!=0x0d){fail(FifoStreamFault::rx_state);return false;}
    return true;
  }
  bool stable_count(uint8_t& out){
    uint8_t prior=0;
    uint64_t prior_time=0;
    for(unsigned i=0;i<kMaxStatusReads;++i){
      const uint64_t t=io_.now_us();
      uint8_t n=0;
      if(!io_.read_count(n)){fail(FifoStreamFault::status_io);return false;}
      if(!check_count(n))return false;
      if(i){
        const bool fast=t>=prior_time && t-prior_time<=kMaxPairUs;
        if(!fast)++s_.slow_status_pairs;
        if(fast && n==prior){out=n;return true;}
      }
      prior=n;prior_time=t;
    }
    ++s_.unstable_status;
    return false; // No bytes read and no known loss yet.
  }
  void service(){
    for(unsigned burst=0;burst<kMaxBursts;++burst){
      if(!check_state())return;
      uint8_t count=0;
      if(!stable_count(count) || count<=1)return;
      // Never read the final byte while RX remains active (TI errata).
      const size_t n=std::min<size_t>(count-1,32);
      uint8_t bytes[32]{};
      if(!io_.read_bytes(bytes,n)){fail(FifoStreamFault::fifo_io);return;}
      s_.bytes_read+=n;
      // Do not publish a burst if a post-read fault may have corrupted it.
      uint8_t after=0;
      if(!io_.read_count(after)){
        s_.discarded_bytes+=n;fail(FifoStreamFault::status_io);return;
      }
      if(!check_count(after) || !check_state()){
        s_.discarded_bytes+=n;return;
      }
      if(!buffer_.append(bytes,n,io_.carrier_high())){
        s_.dropped_bytes+=n;++s_.queue_drops;boundary();
      }else ++s_.chunks;
      occupancy();
      // Small tail drained down to one byte; no need to busy-loop.
      if(after<=1)return;
    }
  }
  IO& io_;
  FifoStreamBuffer<Capacity,Runs> buffer_{};
  FifoStreamStats s_{};
  uint64_t last_poll_=0;
  bool have_poll_=false;
};
} // namespace rflink
