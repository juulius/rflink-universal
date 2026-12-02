#pragma once
// Bounded volatile detail evidence. Seven independent FIFO byte arenas:
// 433.42, 433.92, recognized 868.30, shared short noise, System, Web,
// and unknown 868.30 FIFO packets. No RF hardware configuration changes.
// This is an OPTIONAL companion to LogStore; it never changes log limits/NVS/CSV.
// Construct this object AND its byte arenas in PSRAM on an ESP32-S3.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include "rflink_rx_rssi.hpp"

namespace rflink {
enum class DetailFormat : uint8_t { none=0, pulses=1, packet=2, text=3, carrier_bits=4, fifo_stream=5 };
struct FifoRawMeta {
  uint64_t offset=0, trigger_offset=0;
  uint32_t epoch=0;
  uint8_t incomplete=0;
  // Exact consumer observation from the common capture, not RF edge time.
  // Nonzero configured frequency indicates these two fields were supplied.
  uint32_t configured_frequency_hz=0;
  uint64_t observed_us=0;
  RssiEvidence rssi{};
};
// Volatile storage format, independent of the driver ABI.
struct RmtRawMeta {
  uint64_t completion_us=0;
  uint32_t epoch=0;
  uint32_t callback_sequence=0;
  RssiEvidence rssi{};
};
static_assert(sizeof(RmtRawMeta)<=64);
struct RfDetailMeta {
  uint32_t uptime_ms=0;
  uint32_t frequency_hz=0;
  uint32_t hash=0;
  int32_t frequency_offset_hz=0;
  uint16_t count=0;
  int16_t rssi_dbm_x2=0;
  uint8_t lqi=0;
  uint8_t has_quality=0;
};
constexpr size_t kMaxDetailData=sizeof(RfDetailMeta)+1024*sizeof(int32_t)+sizeof(RmtRawMeta);
struct DetailSnapshot {
  DetailFormat format=DetailFormat::none;
  uint16_t size=0;
  std::array<uint8_t,kMaxDetailData> bytes{};
};
struct DetailStats {
  bool ready=false;
  size_t object_bytes=0;
  std::array<size_t,7> capacity{};
  std::array<size_t,7> used{};
  std::array<size_t,7> entries{};
  std::array<uint64_t,7> evicted{};
  std::array<uint64_t,7> rejected{};
};
class DetailStore {
 public:
  using Allocator=void*(*)(size_t,size_t);
  using Deallocator=void(*)(void*);
  // Keep the same 2368 KiB total byte arenas. Split previous 448 KiB
  // shared-noise arena into 192 KiB short noise + 256 KiB isolated 868
  // unknown packet bytes; existing 868 recognized packets retain 256 KiB.
  // Object/index + arenas must remain below 30% of 8 MiB PSRAM.
  static constexpr size_t kMaxBudgetBytes=2457*1024;
  static constexpr size_t kUnknown868DetailBucket=6;
  static constexpr std::array<size_t,7> kArenaKiB={{512,512,256,192,384,256,256}};
  static constexpr std::array<size_t,7> kEntryLimits={{750,750,250,2000,512,512,500}};
  // Match default per-band Signal+RAW metadata, without growing the index.
  static constexpr size_t kTotalEntries=5274;

  explicit DetailStore(Allocator allocate=&std::calloc,Deallocator release=&std::free)
    :allocate_(allocate),release_(release) {
    size_t offset=0;
    for(size_t i=0;i<rings_.size();++i) {
      rings_[i].entries=index_.data()+offset;
      rings_[i].max_entries=kEntryLimits[i];
      offset+=kEntryLimits[i];
    }
  }
  DetailStore(const DetailStore&)=delete;
  DetailStore& operator=(const DetailStore&)=delete;
  ~DetailStore(){clear();}
  // Startup only. A 50% attempt is permitted if the full allocation fails.
  // Never fall back to internal SRAM via the embedded allocator.
  bool configure(unsigned percent=100,size_t system_reserve_bytes=0) {
    if(ready_ || percent==0 || percent>100 ||
       system_reserve_bytes>4096 || system_reserve_bytes>=kArenaKiB[4]*1024*percent/100)return false;
    clear();
    for(size_t i=0;i<rings_.size();++i) {
      auto& ring=rings_[i];
      ring.capacity=kArenaKiB[i]*1024*percent/100;
      if(i==4)ring.capacity-=system_reserve_bytes; // Explicit budget for shared RX metadata.
      ring.bytes=static_cast<uint8_t*>(allocate_(1,ring.capacity));
      if(!ring.bytes){clear();return false;}
    }
    ready_=true;
    return true;
  }
  bool ready() const {return ready_;}
  // Decoder event sequence is the key for radio; LogStore sequence for System/Web.
  // RF frames are binary, exact and uncompressed. No heap allocation on RX.
  bool save_rf(bool noise,uint8_t radio,uint64_t key,uint32_t uptime_ms,
               uint32_t frequency_hz,const int32_t* pulses,
               const uint8_t* packet,size_t count,bool has_quality=false,
               int16_t rssi_dbm_x2=0,uint8_t lqi=0,
               int32_t frequency_offset_hz=0,
               const void* sync_context=nullptr,size_t sync_context_size=0,
               bool carrier_window=false,const RmtRawMeta* rmt_context=nullptr) {
    if(!ready_ || radio>=3 || key==0 ||
       (!!pulses==!!packet) ||
       (pulses && (count<1 || count>1024)) ||
       (packet && (count<1 || count>(carrier_window?384u:63u))))return false;
    if(carrier_window && (!noise || radio!=2 || !packet || has_quality ||
       (key&(uint64_t(3)<<62))!=(uint64_t(3)<<62)))return false;
    // Optional fixed trailer belongs exclusively to automatic sync RAW,
    // never to legacy FIFO or pulse details. Existing payload/hash unchanged.
    if(sync_context_size && (!sync_context || sync_context_size>64 ||
       !noise || radio!=2 || !packet || (!carrier_window && count!=63) || has_quality ||
       (key&(uint64_t(3)<<62))!=(uint64_t(3)<<62)))return false;
    if(rmt_context && (!pulses || radio>=2 || has_quality || sync_context_size ||
       (key&(uint64_t(3)<<62))!=(uint64_t(3)<<62)))return false;
    RfDetailMeta meta{};
    meta.uptime_ms=uptime_ms;meta.frequency_hz=frequency_hz;
    meta.count=static_cast<uint16_t>(count);
    meta.has_quality=has_quality?1:0;
    meta.rssi_dbm_x2=rssi_dbm_x2;meta.lqi=lqi;
    meta.frequency_offset_hz=frequency_offset_hz;
    uint32_t hash=2166136261u;
    for(size_t i=0;i<count;++i) {
      if(pulses){
        const int64_t value=pulses[i];
        const uint32_t width=static_cast<uint32_t>(value<0?-value:value);
        const uint32_t bucket=((width+10u)/20u)*20u;
        hash^=bucket^(value<0?0x80000000u:0u);
      } else hash^=packet[i];
      hash*=16777619u;
    }
    meta.hash=hash;
    const auto* data=pulses?static_cast<const void*>(pulses):
                              static_cast<const void*>(packet);
    const size_t size=count*(pulses?sizeof(int32_t):sizeof(uint8_t));
    const uint8_t bucket=noise && radio==2 && packet
      ?static_cast<uint8_t>(kUnknown868DetailBucket)
      :static_cast<uint8_t>(noise?3:radio);
    return save(bucket,radio,key,carrier_window?DetailFormat::carrier_bits:
                pulses?DetailFormat::pulses:DetailFormat::packet,
                &meta,sizeof(meta),data,size,rmt_context?static_cast<const void*>(rmt_context):sync_context,
                rmt_context?sizeof(RmtRawMeta):sync_context_size);
  }
  bool save_fifo_stream(uint64_t key,uint32_t ms,const uint8_t* data,size_t count,
                        const FifoRawMeta& stream) {
    if(!ready_ || !key || !data || !count || count>384 ||
       stream.trigger_offset<stream.offset || stream.trigger_offset-stream.offset>=count ||
       (key&(uint64_t(3)<<62))!=(uint64_t(3)<<62))return false;
    RfDetailMeta meta{};
    meta.uptime_ms=ms;meta.frequency_hz=868300000;meta.count=static_cast<uint16_t>(count);
    meta.hash=2166136261u;
    for(size_t i=0;i<count;++i){meta.hash^=data[i];meta.hash*=16777619u;}
    return save(kUnknown868DetailBucket,2,key,DetailFormat::fifo_stream,
                &meta,sizeof(meta),data,count,&stream,sizeof(stream));
  }
  // Only vetted diagnostic text; never arbitrary URL/body/secret/keys.
  // System/Web use radio 255. TX diagnostics may use radio bucket 0..2.
  bool save_text(uint8_t bucket,uint8_t radio,uint64_t key,
                 const char* message,size_t bytes) {
    if(!ready_ || bucket>=rings_.size() || !key || !message ||
       bytes==0 || bytes>512 || (bucket<4 ? radio>=3 : radio!=255))
      return false;
    return save(bucket,radio,key,DetailFormat::text,message,bytes,nullptr,0);
  }
  bool save_text(uint8_t bucket,uint64_t key,const char* message,size_t bytes) {
    return save_text(bucket,255,key,message,bytes);
  }
  bool copy(uint8_t bucket,uint8_t radio,uint64_t key,DetailSnapshot* out) const {
    if(!ready_ || bucket>=rings_.size() || !key || !out)return false;
    std::lock_guard<std::mutex> guard(lock_);
    const auto& r=rings_[bucket];
    for(size_t j=0;j<r.count;++j) {
      const size_t ix=(r.oldest+r.count-1-j)%r.max_entries;
      const auto& e=r.entries[ix];
      if(e.key!=key || e.radio!=radio)continue;
      if(e.length>out->bytes.size())return false;
      out->format=e.format;out->size=e.length;
      read_bytes(r,e.offset,out->bytes.data(),e.length);
      return true;
    }
    return false;
  }
  DetailStats stats() const {
    std::lock_guard<std::mutex> guard(lock_);
    DetailStats s{};s.ready=ready_;s.object_bytes=sizeof(*this);
    for(size_t i=0;i<rings_.size();++i) {
      const auto& r=rings_[i];
      s.capacity[i]=r.capacity;s.used[i]=r.used;s.entries[i]=r.count;
      s.evicted[i]=r.evicted;s.rejected[i]=r.rejected;
    }
    return s;
  }
 private:
  struct Index {
    uint64_t key=0;
    uint32_t offset=0;
    uint16_t length=0;
    uint8_t radio=255;
    DetailFormat format=DetailFormat::none;
  };
  struct Ring {
    uint8_t* bytes=nullptr;
    Index* entries=nullptr;
    size_t max_entries=0,capacity=0,used=0,write=0,oldest=0,count=0;
    uint64_t evicted=0,rejected=0;
  };
  void clear(){
    for(auto& r:rings_) {
      if(r.bytes)release_(r.bytes);
      r.bytes=nullptr;r.capacity=r.used=r.write=r.oldest=r.count=0;
      r.evicted=r.rejected=0;
    }
    ready_=false;
  }
  static void write_bytes(Ring& r,const void* source,size_t size) {
    if(!size)return;
    const size_t first=size<r.capacity-r.write?size:r.capacity-r.write;
    std::memcpy(r.bytes+r.write,source,first);
    if(size>first)std::memcpy(r.bytes,static_cast<const uint8_t*>(source)+first,size-first);
    r.write=(r.write+size)%r.capacity;
  }
  static void read_bytes(const Ring& r,size_t offset,void* target,size_t size) {
    const size_t first=size<r.capacity-offset?size:r.capacity-offset;
    std::memcpy(target,r.bytes+offset,first);
    if(size>first)std::memcpy(static_cast<uint8_t*>(target)+first,r.bytes,size-first);
  }
  bool save(uint8_t bucket,uint8_t radio,uint64_t key,DetailFormat format,
            const void* a,size_t a_size,const void* b,size_t b_size,
            const void* c=nullptr,size_t c_size=0) {
    std::lock_guard<std::mutex> guard(lock_);
    auto& r=rings_[bucket];
    const size_t bytes=a_size+b_size+c_size;
    if(!r.bytes || bytes>r.capacity || bytes>UINT16_MAX ||
       bytes>kMaxDetailData) {++r.rejected;return false;}
    // Evict only this category's oldest details. All other rings are untouched.
    while(r.count && (r.count>=r.max_entries || r.used+bytes>r.capacity)) {
      const auto& old=r.entries[r.oldest];
      r.used-=old.length;
      r.oldest=(r.oldest+1)%r.max_entries;--r.count;++r.evicted;
    }
    const size_t ix=(r.oldest+r.count)%r.max_entries;
    r.entries[ix]={key,static_cast<uint32_t>(r.write),
                  static_cast<uint16_t>(bytes),radio,format};
    write_bytes(r,a,a_size);
    if(b_size)write_bytes(r,b,b_size);
    if(c_size)write_bytes(r,c,c_size);
    r.used+=bytes;++r.count;
    return true;
  }
  Allocator allocate_;
  Deallocator release_;
  mutable std::mutex lock_;
  bool ready_=false;
  std::array<Ring,7> rings_{};
  std::array<Index,kTotalEntries> index_{};
};
static_assert(sizeof(DetailStore)<=89*1024,"Detail index exceeds reserved overhead");
static_assert(sizeof(DetailStore)+2368*1024<=DetailStore::kMaxBudgetBytes,
              "Log details must not exceed 30% PSRAM budget");
static_assert(DetailStore::kMaxBudgetBytes*10<=8u*1024u*1024u*3u,
              "Detailed logs must not exceed 30% of 8 MiB PSRAM");
} // namespace rflink
