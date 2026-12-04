#pragma once
// RFLink v0.7 log store: bounded fixed records, no payloads, strings or
// allocation on the RF receive path. Every ring has its own retention count.
// The single noise ring is shared across all three CC1101 radios.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <mutex>

namespace rflink {
enum class LogStream : uint8_t { signal=0, noise=1, system=2, web=3 };
enum class LogSeverity : uint8_t { info=0, warning=1, error=2 };
enum class LogCode : uint16_t {
  raw_pulses=1, unknown_packet=2, itho=3, ramses=4,
  user_rx_match=5, user_rx_ambiguous=6,
  acurite_609txc=7, fineoffset_wh2=8, // checksummed 433.92 RX only
  boot=10, radio_missing=11, rx_recovered=12, rx_restart_failure=13,
  wifi_connected=14, wifi_disconnected=15, setup_started=16,
  settings_saved=20, settings_rejected=21, ota_attempt=22, ota_rejected=23,
  tx_rejected=30, tx_started=31, tx_driver_complete=32,
  tx_failed=33, tx_restore_failed=34,
  rx_capture_summary=35, // periodic 433 RMT delivery/drop summary; reason in value 0..3
  radio_probe=36, // count=PARTNUM:VERSION, value=esp_err, flag0=boot readback passed
  radio_health_lost=37, // confirmed consecutive identity failures on active RX
  web_page_open=38, web_ui_action=39, web_api_failed=40,
  web_api_success=41, web_client_error=42,
  rx_started=43, rx_stopped=44, rx_driver_error=45,
  rmt_raw_capture=46, // pre-filter GDO2 pulse evidence
  rx868_fifo_overflow=47, rx868_idle_rearmed=48,
  rx868_spi_status_error=49, rx868_fifo_read_error=50,
  rx868_sync_activity=51, // 30s clock/bit summary, NOT an RF packet
  rx868_sync_itho_candidate=52, // Structural Itho; no guaranteed CRC
  rx868_sync_ramses_valid=53, // Native RAMSES checksum accepted
  rx868_sync_queue_loss=54, // Completed sync blocks dropped before decode
  rx868_sync_raw_candidate=55, // Fixed RAW preamble window, NOT a validated message
  rx868_carrier_period=56, // Sampled RF activity only; shared Noise metadata, not a decoded frame
  rx868_carrier_raw=57, // Carrier-triggered clocked evidence, unverified
  rx868_fifo_stream_raw=58, // Carrier-associated continuous FIFO evidence, unverified
  rx_universal_capture_fallback=59, // Migration diagnostics: count=interval, value=reason
  byron_sx_candidate=60, doorbell32_candidate=61 // value: 0 single, 1 repeated timing candidate
  // 868 fault records: system stream, radio=2; count=RXBYTES available,
  // value=ESP-IDF outcome (0 when successful rearm). Detailed MARCSTATE in
  // the existing PSRAM system detail arena; no RF payload is logged.
};
constexpr uint8_t kAnyRadio=255;
constexpr size_t kSignalRadios=3;
constexpr size_t kLogRings=6; // Existing configurable signal/noise/system/web rings.
constexpr size_t kRaw433CaptureRings=2; // Separate 433.42 and 433.92 RAW candidate metadata.
constexpr size_t kRaw433CaptureRetention=500; // Fixed, bounded; not a new NVS setting.
constexpr size_t kUnknown868Retention=500; // FIFO unknown packets, separate from 433 noise.
constexpr size_t kTotalLogRings=kLogRings+kRaw433CaptureRings+1;
constexpr size_t kSystemLogRetention=512;
constexpr size_t kWebLogRetention=512;
constexpr size_t kLogBudgetBytes=1536*1024;

constexpr uint32_t kLogSettingsMagic=0x52464C47; // RFLG
struct LogLimits {
  uint16_t signal[3]={250,250,250};
  uint16_t noise=2000;
};

struct SavedLogLimits {
  uint32_t magic=kLogSettingsMagic;
  uint16_t version=1;
  uint16_t reserved=0;
  LogLimits limits{};
};

// Classify only after decoder dispatch; never gate a decoder based on this
// initial retention heuristic. A failed match is not by itself noise.
enum class Rx433Disposition : uint8_t { noise, raw_candidate, recognized };
inline bool is_doorbell_candidate(LogCode code) {
  return code==LogCode::byron_sx_candidate || code==LogCode::doorbell32_candidate;
}
inline Rx433Disposition classify_433_capture(uint8_t stage,uint16_t original_count,
    uint16_t decoder_count,bool decoded,LogCode code) {
  if(decoded && (code==LogCode::user_rx_match ||
                 code==LogCode::acurite_609txc || code==LogCode::fineoffset_wh2))
    return Rx433Disposition::recognized;
  if(decoded && (code==LogCode::user_rx_ambiguous || is_doorbell_candidate(code)))
    return Rx433Disposition::raw_candidate;
  if(stage==0 && decoded && original_count>=6 && decoder_count>=6)
    return Rx433Disposition::raw_candidate;
  return Rx433Disposition::noise;
}
// Bit 7 identifies a consolidated 433 capture with original evidence.
constexpr uint8_t kUnified433Capture=0x80;
struct LogRecord {
  uint64_t sequence=0;       // Correlation with other records in this boot.
  uint32_t uptime_ms=0;      // Monotonic uptime, not an invented wall-clock time.
  uint32_t correlation_id=0; // Zero when no related operation is known.
  int32_t value=0;           // Sanitized numeric error/status code only.
  uint16_t code=0;           // Enum-backed; never a user-supplied string.
  uint16_t count=0;          // Frame/pulse count, not captured RF data.
  uint8_t stream=0;
  uint8_t radio=kAnyRadio;
  uint8_t severity=0;
  uint8_t flags=0;          // TX: bit0 RX active, bit1 RX restored, bit2 driver called,
                            // bit3 driver accepted, bit4 physical hardware restored.
  uint16_t profile=0;       // TX RF profile; never a paired device ID.
  uint8_t transport=255;    // TX transport (UART/RMT/FIFO), 255 if N/A.
  uint8_t tx_stage=0;       // Failure stage; none if N/A.
  uint8_t repeats=0;        // TX frame repeats; not a rolling-code counter.
  uint16_t rx_decoder_count=0; // 433 decoder input durations incl. synthetic idle.
};
static_assert(sizeof(LogRecord)<=40,"Unexpected log record size");

// Boot-total observed RX events, independent of retention and TX.
struct RxLogCounts {
  std::array<uint64_t,3> messages{};
  std::array<uint64_t,3> candidates{};
};
struct LogStats {
  LogLimits limits{};
  size_t allocated_bytes=0;
  uint32_t used[6]={}; // Existing six categories, stable for the Builder/API.
  uint64_t overwritten[6]={};
  uint32_t capture_used[2]={}; // Additional isolated 433 MHz RAW candidates.
  uint64_t capture_overwritten[2]={};
  uint32_t unknown868_used=0;
  uint64_t unknown868_overwritten=0;
  bool ready=false;
};
struct LogQuery {
  int stream=-1;            // -1 = all; 0/1/2/3 matches LogStream.
  int radio=-1;             // -1 = all; 0/1/2 exact radio.
  bool include_noise=false;
  bool radio_activity=false; // Signal, optional noise, radio-related System events.
};

class LogStore {
 public:
  using Allocator=void*(*)(size_t,size_t);
  using Deallocator=void(*)(void*);
  explicit LogStore(Allocator allocate=&std::calloc,
                    Deallocator release=&std::free)
      :allocate_(allocate),release_(release){}
  LogStore(const LogStore&)=delete;
  LogStore& operator=(const LogStore&)=delete;
  ~LogStore() {
    for(auto& ring:rings_)release_(ring.data);
  }

  static size_t bytes_for(const LogLimits& limits) {
    return (size_t(limits.signal[0])+limits.signal[1]+limits.signal[2]+
            limits.noise+kSystemLogRetention+kWebLogRetention+
            kRaw433CaptureRings*kRaw433CaptureRetention+
            kUnknown868Retention)*sizeof(LogRecord);
  }
  static bool valid_limits(const LogLimits& limits) {
    return limits.signal[0]<=4000 && limits.signal[1]<=4000 &&
           limits.signal[2]<=4000 && limits.noise<=10000 &&
           bytes_for(limits)<=kLogBudgetBytes;
  }

  // All-or-nothing resize, preserving the newest records and overwritten
  // counters. Any allocator failure leaves all existing rings untouched.
  // The new fixed RAW capture metadata rings are not stored in the NVS limits.
  bool configure(const LogLimits& limits) {
    if(!valid_limits(limits))return false;
    std::lock_guard<std::mutex> lock(mutex_);
    const size_t requested[kTotalLogRings]={
      limits.signal[0],limits.signal[1],limits.signal[2],
      limits.noise,kSystemLogRetention,kWebLogRetention,
      kRaw433CaptureRetention,kRaw433CaptureRetention,kUnknown868Retention
    };
    std::array<Ring,kTotalLogRings> next{};
    for(size_t i=0;i<next.size();++i) {
      next[i].capacity=requested[i];
      if(requested[i]) {
        next[i].data=static_cast<LogRecord*>(allocate_(requested[i],sizeof(LogRecord)));
        if(!next[i].data) {
          for(auto& ring:next)release_(ring.data);
          return false;
        }
      }
      const Ring& prior=rings_[i];
      next[i].overwritten=prior.overwritten;
      const size_t keep=std::min(prior.count,next[i].capacity);
      next[i].overwritten+=prior.count-keep;
      for(size_t j=0;j<keep;++j){
        const size_t index=(prior.head+prior.capacity-keep+j)%prior.capacity;
        next[i].data[j]=prior.data[index];
      }
      next[i].count=keep;
      next[i].head=keep==next[i].capacity?0:keep;
    }
    for(size_t i=0;i<rings_.size();++i){
      release_(rings_[i].data);
      rings_[i]=next[i];
    }
    limits_=limits;
    ready_=true;
    return true;
  }

  uint64_t push(LogStream stream,LogCode code,uint32_t uptime_ms,
            uint8_t radio=kAnyRadio,LogSeverity level=LogSeverity::info,
            uint16_t count=0,int32_t value=0,uint32_t correlation_id=0,
            uint8_t flags=0,uint16_t profile=0,uint8_t transport=255,
            uint8_t tx_stage=0,uint8_t repeats=0,uint16_t rx_decoder_count=0) {
    const auto stream_id=static_cast<unsigned>(stream);
    if(stream_id>3)return 0;
    if((stream==LogStream::signal||stream==LogStream::noise) && radio>=3)return 0;
    std::lock_guard<std::mutex> lock(mutex_);
    // Long RAW candidates must NEVER evict decoded device or RAMSES log
    // entries from the existing per-radio signal rings. Keep the original
    // signal stream value so log queries, paging, CSV and RF detail lookup
    // remain backwards compatible. Route only this precise code and band.
    const size_t index=(stream==LogStream::signal &&
                        (code==LogCode::rmt_raw_capture ||
                         ((code==LogCode::user_rx_ambiguous || is_doorbell_candidate(code)) && (flags&kUnified433Capture))) && radio<2)
      ?kLogRings+radio
      :(radio==2 && ((stream==LogStream::noise && code==LogCode::unknown_packet) ||
                       (stream==LogStream::signal && (code==LogCode::rx868_sync_raw_candidate || code==LogCode::rx868_carrier_raw || code==LogCode::rx868_fifo_stream_raw))))
      ?kLogRings+kRaw433CaptureRings
      :stream==LogStream::signal?radio:
       stream==LogStream::noise?3:stream==LogStream::system?4:5;
    Ring& ring=rings_[index];
    if(!ready_)return 0;
    if(radio<3) {
      if(stream==LogStream::signal &&
         (code==LogCode::itho || code==LogCode::ramses ||
          code==LogCode::user_rx_match || code==LogCode::acurite_609txc ||
          code==LogCode::fineoffset_wh2 || code==LogCode::rx868_sync_ramses_valid))
        ++rx_counts_.messages[radio];
      if((stream==LogStream::signal &&
          (code==LogCode::rmt_raw_capture || code==LogCode::rx868_sync_raw_candidate || code==LogCode::rx868_carrier_raw || code==LogCode::rx868_fifo_stream_raw ||
           ((code==LogCode::user_rx_ambiguous || is_doorbell_candidate(code)) && (flags&kUnified433Capture)))) ||
         (stream==LogStream::noise && code==LogCode::unknown_packet))
        ++rx_counts_.candidates[radio];
    }
    const uint64_t sequence=next_sequence_++;
    if(!ring.capacity) {++ring.overwritten;return 0;}
    ring.data[ring.head]={sequence,uptime_ms,correlation_id,value,
      static_cast<uint16_t>(code),count,static_cast<uint8_t>(stream),radio,
      static_cast<uint8_t>(level),flags,profile,transport,tx_stage,repeats,rx_decoder_count};
    ring.head=(ring.head+1)%ring.capacity;
    if(ring.count<ring.capacity)++ring.count;
    else ++ring.overwritten;
    return sequence;
  }

  // Returns latest matching records in chronological order, without heap
  // allocation. Caller-owned output avoids exposing a live buffer to HTTP.
  size_t recent(LogRecord* out,size_t maximum,LogQuery query={}) const {
    if(!out||!maximum||query.stream>3||query.stream< -1||
       query.radio>2||query.radio< -1)return 0;
    std::lock_guard<std::mutex> lock(mutex_);
    size_t used=0;
    for(const Ring& ring:rings_) {
      for(size_t n=0;n<ring.count;++n){
        const auto& record=ring.data[(ring.head+ring.capacity-ring.count+n)%ring.capacity];
        if(!matches(record,query))continue;
        if(used==maximum && record.sequence<=out[0].sequence)continue;
        if(used==maximum){
          for(size_t j=1;j<used;++j)out[j-1]=out[j];
          --used;
        }
        size_t j=used++;
        while(j>0 && out[j-1].sequence>record.sequence){
          out[j]=out[j-1];
          --j;
        }
        out[j]=record;
      }
    }
    return used;
  }

  // Paging for CSV export: return the earliest records after 'after',
  // bounded by the sequence that existed when export began. The RF worker
  // never waits for an HTTP send: the log mutex is released per page.
  // A volatile ring can overwrite records during long downloads; do not
  // present this as a lossless or persistent capture.
  uint64_t latest_sequence() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return next_sequence_-1;
  }
  size_t page_after(LogRecord* out,size_t maximum,uint64_t after,
                    uint64_t up_to,LogQuery query={}) const {
    if(!out || maximum==0 || after>=up_to ||
       query.stream>3 || query.stream< -1 ||
       query.radio>2 || query.radio< -1)return 0;
    std::lock_guard<std::mutex> lock(mutex_);
    size_t used=0;
    for(const Ring& ring:rings_){
      for(size_t n=0;n<ring.count;++n){
        const auto& record=ring.data[(ring.head+ring.capacity-ring.count+n)%ring.capacity];
        if(record.sequence<=after || record.sequence>up_to)continue;
        if(!matches(record,query))continue;
        if(used==maximum && record.sequence>=out[used-1].sequence)continue;
        if(used==maximum)--used;
        size_t j=used++;
        while(j>0 && out[j-1].sequence>record.sequence){
          out[j]=out[j-1];--j;
        }
        out[j]=record;
      }
    }
    return used;
  }

  // Snapshot-stable cursor paging. Walk only as far back in each ring as
  // necessary and merge all independently retained monotonically sequenced rings. This avoids
  // a full collection/sort or long-held log mutex on the active RX path.
  // The caller may request maximum+1 to detect older retained records.
  size_t page_before(LogRecord* out,size_t maximum,uint64_t before,
                     uint64_t up_to,LogQuery query={}) const {
    if(!out || maximum==0 || query.stream>3 || query.stream< -1 ||
       query.radio>2 || query.radio< -1)return 0;
    std::lock_guard<std::mutex> lock(mutex_);
    const uint64_t end=up_to?up_to:next_sequence_-1;
    std::array<size_t,kTotalLogRings> left{};
    for(size_t i=0;i<rings_.size();++i)left[i]=rings_[i].count;
    size_t used=0;
    while(used<maximum){
      size_t selected=rings_.size();
      uint64_t newest=0;
      for(size_t i=0;i<rings_.size();++i){
        const Ring& ring=rings_[i];
        while(left[i]){
          const size_t offset=ring.count-left[i];
          const auto& rec=ring.data[(ring.head+ring.capacity-1-offset)%ring.capacity];
          if(rec.sequence>end || (before && rec.sequence>=before) ||
             !matches(rec,query)){--left[i];continue;}
          if(selected==rings_.size() || rec.sequence>newest){
            selected=i;newest=rec.sequence;
          }
          break;
        }
      }
      if(selected==rings_.size())break;
      const Ring& ring=rings_[selected];
      const size_t offset=ring.count-left[selected];
      out[used++]=ring.data[(ring.head+ring.capacity-1-offset)%ring.capacity];
      --left[selected];
    }
    std::reverse(out,out+used); // Keep the original oldest-to-newest API order.
    return used;
  }

  RxLogCounts rx_counts() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return rx_counts_;
  }

  LogStats stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    LogStats s{};
    s.limits=limits_;
    s.allocated_bytes=ready_?bytes_for(limits_):0;
    s.ready=ready_;
    for(size_t i=0;i<kLogRings;++i) {
      s.used[i]=static_cast<uint32_t>(rings_[i].count);
      s.overwritten[i]=rings_[i].overwritten;
    }
    for(size_t i=0;i<kRaw433CaptureRings;++i){
      s.capture_used[i]=static_cast<uint32_t>(rings_[kLogRings+i].count);
      s.capture_overwritten[i]=rings_[kLogRings+i].overwritten;
    }
    s.unknown868_used=static_cast<uint32_t>(
      rings_[kLogRings+kRaw433CaptureRings].count);
    s.unknown868_overwritten=rings_[kLogRings+kRaw433CaptureRings].overwritten;
    return s;
  }

 private:
  static bool matches(const LogRecord& record,const LogQuery& query) {
    if(query.radio>=0 && record.radio!=static_cast<uint8_t>(query.radio))
      return false;
    if(query.radio_activity){
      // A Radio tab combines all three signal rings with their diagnostic
      // system events; never show unrelated Web or generic System entries.
      const bool signal=record.stream==static_cast<uint8_t>(LogStream::signal);
      const bool noise=record.stream==static_cast<uint8_t>(LogStream::noise);
      const bool diagnostics=record.stream==static_cast<uint8_t>(LogStream::system)
        && record.radio<3 && (
          record.code==static_cast<uint16_t>(LogCode::radio_missing) ||
          record.code==static_cast<uint16_t>(LogCode::rx_recovered) ||
          record.code==static_cast<uint16_t>(LogCode::rx_restart_failure) ||
          record.code==static_cast<uint16_t>(LogCode::rx_capture_summary) ||
          record.code==static_cast<uint16_t>(LogCode::radio_probe) ||
          record.code==static_cast<uint16_t>(LogCode::radio_health_lost) ||
          record.code==static_cast<uint16_t>(LogCode::rx_started) ||
          record.code==static_cast<uint16_t>(LogCode::rx_stopped) ||
          record.code==static_cast<uint16_t>(LogCode::rx_driver_error) ||
          record.code==static_cast<uint16_t>(LogCode::rx868_fifo_overflow) ||
          record.code==static_cast<uint16_t>(LogCode::rx868_idle_rearmed) ||
          record.code==static_cast<uint16_t>(LogCode::rx868_spi_status_error) ||
          record.code==static_cast<uint16_t>(LogCode::rx868_fifo_read_error) ||
          record.code==static_cast<uint16_t>(LogCode::rx868_sync_activity) ||
          record.code==static_cast<uint16_t>(LogCode::rx868_sync_queue_loss));
      return signal || (noise && query.include_noise) || diagnostics;
    }
    if(query.stream>=0 && record.stream!=static_cast<uint8_t>(query.stream))
      return false;
    if(record.stream==static_cast<uint8_t>(LogStream::noise) &&
       !query.include_noise && query.stream!=static_cast<int>(LogStream::noise))
      return false;
    return true;
  }
  struct Ring {
    LogRecord* data=nullptr;
    size_t capacity=0;
    size_t count=0;
    size_t head=0;
    uint64_t overwritten=0;
  };
  Allocator allocate_;
  Deallocator release_;
  mutable std::mutex mutex_;
  std::array<Ring,kTotalLogRings> rings_{};
  LogLimits limits_{};
  RxLogCounts rx_counts_{};
  uint64_t next_sequence_=1;
  bool ready_=false;
};
} // namespace rflink
