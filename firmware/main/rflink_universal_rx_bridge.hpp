#pragma once
// Migration bridge for retained pulse and FIFO evidence. The ordinary
// consumer owns this staging object; no ISR or dedicated FIFO task may call it.
// No heap allocation, raw copy or serialization is performed here.
#include "rflink_universal_rx_finalize.hpp"
#include "rflink_fifo_raw_window.hpp"
#include "rflink_log_details.hpp"
#include "rflink_retained_identity.hpp"
#include "rflink_rx_quality_projection.hpp"
#include <cstdio>
#include <new>

namespace rflink {
namespace universal {

class RetainedCaptureStage {
  RxCapture capture_{};
  // Maximum ID: retained-v1: + uint32 boot + ':' + radio 0..2 + ':'
  // + uint64 event + NUL = 46 bytes. The boot text borrows the same buffer.
  char capture_text_[48]{};
 public:
  RetainedCaptureStage()=default;
  RetainedCaptureStage(const RetainedCaptureStage&)=delete;
  RetainedCaptureStage& operator=(const RetainedCaptureStage&)=delete;

  // The legacy event sequence uniquely identifies one retained capture within
  // a boot. It is not a hardware callback count or RF transmission number.
  // Identity is device-local; never compare it across devices without scope.
  bool begin_identity(uint32_t boot,uint64_t event_sequence,uint8_t radio) {
    // Reconstruct in place, avoiding a multi-KiB temporary on the task stack.
    capture_.~RxCapture();
    new(&capture_) RxCapture{};
    if(!boot || !event_sequence || radio>=3)return false;
    const auto id=retained_identity(capture_text_,sizeof(capture_text_),boot,radio,event_sequence);
    if(!id)return false;
    const Text identity(capture_text_,id);
    constexpr size_t prefix=sizeof("retained-v1:")-1;
    const size_t separator=identity.find(':',prefix);
    if(separator==Text::npos || separator<=prefix)return false;
    capture_.identity.boot_id.set(identity.substr(prefix,separator-prefix),State::reported,"persistent_boot_sequence");
    capture_.identity.capture_id.set(Text(capture_text_,id),State::derived,"retained_event_identity_v1");
    capture_.identity.capture_sequence.set(event_sequence,State::derived,"retained_event_sequence");
    capture_.identity.event_sequence.set(event_sequence,State::reported,"log_store_sequence");
    capture_.identity.radio_id.set(radio,State::reported,"receiver_adapter");
    return true;
  }
  bool begin(uint32_t boot,uint64_t event_sequence,uint8_t radio,
             uint32_t frequency_hz,uint32_t epoch,uint64_t observed_us,RxRawView raw) {
    if(!frequency_hz || !begin_identity(boot,event_sequence,radio))return false;
    capture_.identity.rx_epoch.set(epoch,State::reported,"receiver_epoch");
    capture_.rf.frequency_hz.set(frequency_hz,State::reported,"configured_receive_profile");
    capture_.time.observed_at_us.set(observed_us,State::reported,"consumer_monotonic_clock");
    capture_.time.time_basis.set("consumer_uptime",State::reported,"receiver_adapter");
    capture_.raw=raw;
    return true;
  }
  RxCapture& staging(){return capture_;}
  const RxCapture& capture()const{return capture_;}
};

// Existing storage is deliberately a compatibility sink: it translates the
// typed universal capture back to the exact old compact binary representation.
// No second log row, buffer, RAW copy, or new public JSON field is created.
class LegacyFifoDetailSink final:public RxCaptureSink {
  DetailStore& store_;
  uint64_t key_;
  uint32_t ms_;
  RssiEvidence rssi_;
 public:
  bool saved=false;
  LegacyFifoDetailSink(DetailStore& store,uint64_t key,uint32_t ms,RssiEvidence rssi={}):
    store_(store),key_(key),ms_(ms),rssi_(rssi){}
  void on_capture(const RxCapture& c) override {
    const auto* offset=c.raw_metadata.source_offset.value();
    const auto* trigger=c.raw_metadata.trigger_offset.value();
    const auto* epoch=c.identity.rx_epoch.value();
    const auto* state=c.integrity.capture_state.value();
    const auto* unit=c.raw_metadata.source_offset_unit.value();
    const auto* trigger_unit=c.raw_metadata.trigger_offset_unit.value();
    if(c.raw.kind()!=EvidenceKind::fifo_bytes || !offset || !trigger ||
       !epoch || *epoch>UINT32_MAX || !state ||
       (*state!="incomplete" && *state!="complete_window") ||
       !unit || *unit!="bytes" || !trigger_unit || *trigger_unit!="bytes")return;
    FifoRawMeta meta{};
    meta.offset=*offset;meta.trigger_offset=*trigger;
    meta.epoch=static_cast<uint32_t>(*epoch);
    meta.incomplete=*state=="incomplete"?1:0;
    const auto* observed=c.time.observed_at_us.value();
    const auto* frequency=c.rf.frequency_hz.value();
    if(!observed || !frequency || *frequency>UINT32_MAX)return;
    meta.rssi=rssi_;
    meta.observed_us=*observed;
    meta.configured_frequency_hz=static_cast<uint32_t>(*frequency);
    saved=store_.save_fifo_stream(key_,ms_,c.raw.bytes(),c.raw.count(),meta);
  }
};

// The same window metadata feeds decoder input and retained evidence.
inline void describe_fifo_window(RxCapture& c,const FifoRawWindow& w,
                                 uint64_t observed_us,const RssiEvidence& rssi) {
  project_rssi(c.quality,rssi);
  c.identity.rx_epoch.set(w.epoch,State::reported,"receiver_epoch");
  c.time.observed_at_us.set(observed_us,State::reported,"consumer_monotonic_clock");
  c.time.time_basis.set("consumer_uptime",State::reported,"receiver_adapter");
  c.rf.transport.set("streaming_fifo",State::reported,"receiver_adapter");
  c.rf.modulation.set("fsk2",State::reported,"configured_receive_profile");
  c.raw_metadata.original_format.set("fifo_stream_hex",State::reported,"legacy_detail_format");
  c.raw_metadata.capture_phase.set("carrier_associated_window",State::reported,"receiver_adapter");
  c.raw_metadata.source_offset.set(w.offset,State::reported,"fifo_stream_coordinate");
  c.raw_metadata.source_offset_unit.set("bytes",State::reported,"fifo_stream_coordinate");
  c.raw_metadata.trigger_offset.set(w.trigger_offset,State::reported,"fifo_stream_coordinate");
  c.raw_metadata.trigger_offset_unit.set("bytes",State::reported,"fifo_stream_coordinate");
  c.integrity.capture_state.set(w.incomplete?"incomplete":"complete_window",State::reported,"window_collector");
}

inline CaptureCheck dispatch_retained_fifo(RetainedCaptureStage& stage,
    uint32_t boot,uint64_t event_sequence,uint64_t observed_us,
    const FifoRawWindow& w,RxCaptureSink& sink,const RssiEvidence& rssi={}) {
  // Avoid reading beyond the collector's owned byte array if it is corrupt.
  const auto raw=w.size<=w.bytes.size()
    ?RxRawView::packed(EvidenceKind::fifo_bytes,w.bytes.data(),w.size):RxRawView{};
  if(!stage.begin(boot,event_sequence,2,868299900u,w.epoch,observed_us,raw))
    return CaptureCheck::missing_identity;
  auto& c=stage.staging();
  describe_fifo_window(c,w,observed_us,rssi);
  // No hardware CRC, carrier boundary, packet completeness, RSSI or duration
  // inferred from a FIFO window. Preserve precisely what the collector knows.
  return dispatch_capture(c,sink);
}
// The pulse adapter borrows the original pre-filter scratch while its
// metadata lives in a separate shared consumer staging object.
inline CaptureCheck dispatch_retained_pulses(RetainedCaptureStage& stage,
    uint32_t boot,uint64_t event_sequence,uint8_t radio,uint32_t frequency_hz,
    const int32_t* pulses,size_t count,uint8_t outcome,const RmtRawMeta& evidence,
    RxCaptureSink& sink) {
  if(outcome>2)return CaptureCheck::conflicting_raw_metadata;
  if(!stage.begin(boot,event_sequence,radio,frequency_hz,evidence.epoch,
      evidence.completion_us,RxRawView::pulses(pulses,count)))
    return CaptureCheck::missing_identity;
  auto& c=stage.staging();
  project_rssi(c.quality,evidence.rssi);
  c.identity.callback_sequence.set(evidence.callback_sequence,State::reported,"rmt_completion_metadata");
  c.time.observed_at_us.set(evidence.completion_us,State::reported,"rmt_completion_callback");
  c.time.time_basis.set("rmt_completion_callback",State::reported,"receiver_adapter");
  c.rf.transport.set("gdo_rmt",State::reported,"receiver_adapter");
  c.rf.modulation.set("ook",State::reported,"configured_receive_profile");
  c.raw_metadata.original_format.set("signed_pulses_us",State::reported,"legacy_detail_format");
  c.raw_metadata.capture_phase.set("pre_filter_rmt",State::reported,"receiver_adapter");
  c.integrity.capture_state.set(outcome==2?"incomplete":"complete_window",State::reported,"rmt_completion");
  c.integrity.saturation.set(outcome==2,State::reported,"rmt_completion");
  c.integrity.truncation.set(outcome==2,State::reported,"rmt_completion");
  // No on-air boundary, bit count, frame verdict or RSSI inference.
  return dispatch_capture(c,sink);
}

class LegacyPulseDetailSink final:public RxCaptureSink {
  DetailStore& store_;
  uint64_t key_;
  uint32_t ms_;
  bool noise_;
  uint32_t callback_sequence_; // Callback provenance, not capture identity.
  RssiEvidence rssi_;
 public:
  bool saved=false;
  LegacyPulseDetailSink(DetailStore& store,uint64_t key,uint32_t ms,bool noise,
                        uint32_t callback_sequence,RssiEvidence rssi={}):
    store_(store),key_(key),ms_(ms),noise_(noise),callback_sequence_(callback_sequence),rssi_(rssi){}
  void on_capture(const RxCapture& c) override {
    const auto* radio=c.identity.radio_id.value();
    const auto* frequency=c.rf.frequency_hz.value();
    const auto* epoch=c.identity.rx_epoch.value();
    const auto* observed=c.time.observed_at_us.value();
    if(c.raw.kind()!=EvidenceKind::signed_pulses_us || !radio || *radio>=2 ||
       !frequency || *frequency>UINT32_MAX || !epoch || *epoch>UINT32_MAX || !observed)return;
    const RmtRawMeta meta{*observed,static_cast<uint32_t>(*epoch),callback_sequence_,rssi_};
    saved=store_.save_rf(noise_,static_cast<uint8_t>(*radio),key_,ms_,
      static_cast<uint32_t>(*frequency),c.raw.pulses(),nullptr,c.raw.count(),
      false,0,0,0,nullptr,0,false,&meta);
  }
};

// The existing 4 KiB pre-filter RMT scratch and FIFO staging are mutually
// exclusive on the same consumer task. No extra PSRAM or stack buffer.
// Only use the FIFO lease between completed RMT poll/finalize calls.
// This remains the FIFO fallback when separate shared metadata is unavailable.
struct PulseScratch { int32_t data[1024]; };
class RetainedCaptureWorkspace {
  union Storage {
    PulseScratch pulses;
    RetainedCaptureStage fifo;
    Storage():pulses{}{}
    ~Storage(){}
  } storage_;
 public:
  RetainedCaptureWorkspace()=default;
  RetainedCaptureWorkspace(const RetainedCaptureWorkspace&)=delete;
  RetainedCaptureWorkspace& operator=(const RetainedCaptureWorkspace&)=delete;
  int32_t* pulses(){return storage_.pulses.data;}
  class FifoLease {
    RetainedCaptureWorkspace& owner_;
   public:
    explicit FifoLease(RetainedCaptureWorkspace& owner):owner_(owner){
      owner_.storage_.pulses.~PulseScratch();
      new(&owner_.storage_.fifo) RetainedCaptureStage();
    }
    FifoLease(const FifoLease&)=delete;
    FifoLease& operator=(const FifoLease&)=delete;
    ~FifoLease(){
      owner_.storage_.fifo.~RetainedCaptureStage();
      new(&owner_.storage_.pulses) PulseScratch;
    }
    RetainedCaptureStage& stage(){return owner_.storage_.fifo;}
  };
};
static_assert(sizeof(RetainedCaptureWorkspace)<=1024*sizeof(int32_t),
              "shared staging must fit the existing 4 KiB detail scratch");
} // namespace universal
} // namespace rflink
