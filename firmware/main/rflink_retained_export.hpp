#pragma once
// Project the existing compact retained detail into the already-defined common
// capture serializer. Export worker only; never use this workspace in RX.
#include "rflink_universal_rx_bridge.hpp"
#include "rflink_universal_rx_json.hpp"
#include "rflink_log_store.hpp"

namespace rflink::universal {
inline bool is_retained_capture_event(const LogRecord& e) {
  return e.stream<=1 && ((e.radio<2 && (e.flags&kUnified433Capture)) ||
    (e.radio==2 && e.code==static_cast<uint16_t>(LogCode::rx868_fifo_stream_raw)));
}

struct RetainedExportWorkspace {
  DetailSnapshot snapshot{};
  RetainedCaptureStage stage;
  CaptureExportInfo info;
  // DetailSnapshot contains object representations, not live int32_t objects.
  // One reusable aligned export-only scratch avoids aliasing/unaligned reads.
  int32_t pulses[1024]{};
  char hash[16]{};

  bool project(uint32_t boot,const LogRecord& e,const DetailStore* store,
               uint64_t event_utc_ms=0) {
    if(!is_retained_capture_event(e) || !stage.begin_identity(boot,e.sequence,e.radio))return false;
    info=CaptureExportInfo{};
    info.category.set(e.stream==1?"noise":"signal",State::reported,"log_event_stream");
    const bool pulse=e.radio<2;
    const auto code=static_cast<LogCode>(e.code);
    info.decode_state.set(is_doorbell_candidate(code)?"reported_candidate":
      code==LogCode::user_rx_ambiguous?"reported_ambiguous":
      (code==LogCode::user_rx_match || code==LogCode::acurite_609txc ||
       code==LogCode::fineoffset_wh2)?"reported_recognized":"unverified",
      State::reported,"legacy_log_event_disposition");
    auto& c=stage.staging();
    c.raw_metadata.capture_phase.set(pulse?"pre_filter_rmt":"carrier_associated_window",
      State::reported,"retained_event_kind");
    if(e.correlation_id && pulse)c.identity.correlation_id.set(e.correlation_id,State::reported,"log_event_correlation");
    // Millisecond log event time is not a measured on-air boundary.
    c.time.observed_at_us.set(uint64_t(e.uptime_ms)*1000,State::derived,"log_uptime_ms_scaled");
    c.time.time_basis.set("consumer_log_uptime_ms",State::reported,"log_event_timestamp");
    if(event_utc_ms)c.time.utc_timestamp_ms.set(event_utc_ms,State::derived,"log_event_clock_anchor");
    if(!pulse)c.identity.rx_epoch.set(e.correlation_id,State::reported,"fifo_event_epoch");
    const auto missing=[&](Text state,Text reason){
      c.raw=RxRawView{};
      info.raw_state.set(state,State::reported,"retained_detail_lookup");
      info.reason.set(reason,State::reported,"retained_detail_lookup");
      return true;
    };
    if(!store || !store->ready())return missing("unavailable","detail_store_unavailable");
    const uint64_t key=(uint64_t(3)<<62)|e.sequence;
    const bool found=pulse
      ?store->copy(e.radio,e.radio,key,&snapshot) || store->copy(3,e.radio,key,&snapshot)
      :store->copy(static_cast<uint8_t>(DetailStore::kUnknown868DetailBucket),e.radio,key,&snapshot);
    if(!found)return missing("unavailable","not_retained_or_overwritten");
    if(snapshot.size<sizeof(RfDetailMeta) ||
       snapshot.format!=(pulse?DetailFormat::pulses:DetailFormat::fifo_stream))
      return missing("invalid","invalid_detail_format");
    RfDetailMeta meta{};
    std::memcpy(&meta,snapshot.bytes.data(),sizeof(meta));
    const size_t n=meta.count;
    const size_t data_bytes=n*(pulse?sizeof(int32_t):1u);
    const size_t tail=pulse?sizeof(RmtRawMeta):sizeof(FifoRawMeta);
    if(!n || n>(pulse?1024u:384u) || n!=e.count ||
       snapshot.size!=sizeof(meta)+data_bytes+tail || !meta.frequency_hz)
      return missing("invalid","invalid_detail_length");
    const auto* data=snapshot.bytes.data()+sizeof(meta);
    if(pulse){
      RmtRawMeta p{};
      std::memcpy(&p,data+data_bytes,sizeof(p));
      project_rssi(c.quality,p.rssi);
      std::memcpy(pulses,data,data_bytes);
      c.raw=RxRawView::pulses(pulses,n);
      c.identity.rx_epoch.set(p.epoch,State::reported,"rmt_completion_metadata");
      c.identity.callback_sequence.set(p.callback_sequence,State::reported,"rmt_completion_metadata");
      c.time.observed_at_us.set(p.completion_us,State::reported,"rmt_completion_callback");
      c.time.time_basis.set("rmt_completion_callback",State::reported,"rmt_completion_metadata");
      c.rf.frequency_hz.set(meta.frequency_hz,State::reported,"retained_configured_receive_profile");
      c.rf.modulation.set("ook",State::reported,"retained_receive_profile");
      c.rf.transport.set("gdo_rmt",State::reported,"retained_evidence");
      c.raw_metadata.original_format.set("signed_pulses_us",State::reported,"retained_detail_format");
      if(code==LogCode::rmt_raw_capture && e.value>=0 && e.value<=5){
        c.integrity.saturation.set(e.value==2,State::reported,"rmt_log_outcome");
        c.integrity.truncation.set(e.value==2,State::reported,"rmt_log_outcome");
        c.integrity.capture_state.set(e.value==2?"incomplete":"complete_window",State::reported,"rmt_log_outcome");
      }
    }else{
      FifoRawMeta p{};
      std::memcpy(&p,data+data_bytes,sizeof(p));
      project_rssi(c.quality,p.rssi);
      if(p.epoch!=e.correlation_id || p.incomplete>1 ||
         p.trigger_offset<p.offset || p.trigger_offset-p.offset>=n)
        return missing("invalid","invalid_fifo_provenance");
      c.raw=RxRawView::packed(EvidenceKind::fifo_bytes,data,n);
      c.identity.rx_epoch.set(p.epoch,State::reported,"fifo_stream_coordinate");
      if(p.configured_frequency_hz){
        c.rf.frequency_hz.set(p.configured_frequency_hz,State::reported,"retained_configured_receive_profile");
        c.time.observed_at_us.set(p.observed_us,State::reported,"consumer_monotonic_clock");
        c.time.time_basis.set("consumer_uptime",State::reported,"retained_fifo_metadata");
      }else c.rf.frequency_hz.set(meta.frequency_hz,State::reported,"legacy_frequency_label");
      c.rf.modulation.set("fsk2",State::reported,"retained_receive_profile");
      c.rf.transport.set("streaming_fifo",State::reported,"retained_evidence");
      c.raw_metadata.original_format.set("fifo_stream_hex",State::reported,"retained_detail_format");
      c.raw_metadata.source_offset.set(p.offset,State::reported,"fifo_stream_coordinate");
      c.raw_metadata.source_offset_unit.set("bytes",State::reported,"fifo_stream_coordinate");
      c.raw_metadata.trigger_offset.set(p.trigger_offset,State::reported,"fifo_stream_coordinate");
      c.raw_metadata.trigger_offset_unit.set("bytes",State::reported,"fifo_stream_coordinate");
      c.integrity.capture_state.set(p.incomplete?"incomplete":"complete_window",State::reported,"window_collector");
    }
    const auto checked=finalize_capture(c);
    if(checked!=CaptureCheck::ok)return missing("invalid","common_capture_validation_failed");
    const int length=std::snprintf(hash,sizeof(hash),"%08lx",static_cast<unsigned long>(meta.hash));
    if(length==8){
      c.raw_metadata.payload_hash.set(Text(hash,8),State::reported,"legacy_detail_hash");
      c.raw_metadata.hash_algorithm.set(pulse?"fnv1a32_rounded_pulse_width_sign":"fnv1a32_bytes",
        State::reported,"legacy_detail_hash");
    }
    info.raw_state.set("retained",State::reported,"retained_detail_lookup");
    return true;
  }
  bool write(JsonWrite writer,void* context) const {
    // All callers serialize immediately, before this workspace is reused.
    return serialize_capture_json(stage.capture(),writer,context,&info);
  }
};
static_assert(sizeof(RetainedExportWorkspace)<=16u*1024u,"bounded export-only workspace");
} // namespace rflink::universal
