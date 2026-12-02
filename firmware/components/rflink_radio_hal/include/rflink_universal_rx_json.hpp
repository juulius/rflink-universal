#pragma once
// Phase B2: bounded streaming JSON writer for private diagnostic export.
// No allocations or RAW copies in the writer, no hardware or logging calls.
// Export context only: never call in the ISR or acquisition deadline worker.
// The consumer must discard/abort a partially written document on failure.
#include "rflink_universal_rx_finalize.hpp"
#include <cstdio>

namespace rflink::universal {
// Callback consumes each fragment synchronously; it must not retain Text.
// This is a private export writer, not a compact/shareable report serializer.
using JsonWrite = bool(*)(void*,Text);
inline constexpr size_t kMaxUniversalJsonBytes=128u*1024u;

inline Text state_name(State s) {
  switch(s) {
    case State::measured: return "measured";
    case State::estimated: return "estimated";
    case State::not_measured: return "not_measured";
    case State::not_supported: return "not_supported";
    case State::unavailable: return "unavailable";
    case State::stale: return "stale";
    case State::invalid: return "invalid";
    case State::not_applicable: return "not_applicable";
    case State::reported: return "reported";
    case State::derived: return "derived";
    case State::not_recorded: return "not_recorded";
  }
  return "invalid";
}

class RxJsonWriter {
  JsonWrite write_;
  void* context_;
  size_t used_=0;
  bool ok_=true;
 public:
  RxJsonWriter(JsonWrite write,void* context):write_(write),context_(context),ok_(write!=nullptr){}
  bool good() const {return ok_;}
  void put(Text s) {
    if(!ok_ || s.empty())return;
    if(s.size()>kMaxUniversalJsonBytes-used_ || !write_(context_,s)){ok_=false;return;}
    used_+=s.size();
  }
  // Reject malformed UTF-8 rather than emitting invalid JSON or altering source.
  static bool utf8(Text s) {
    size_t i=0;
    while(i<s.size()){
      const auto a=static_cast<uint8_t>(s[i++]);
      if(a<0x80)continue;
      unsigned n=0;uint8_t lo=0x80,hi=0xbf;
      if(a>=0xc2 && a<=0xdf)n=1;
      else if(a>=0xe0 && a<=0xef){n=2;if(a==0xe0)lo=0xa0;if(a==0xed)hi=0x9f;}
      else if(a>=0xf0 && a<=0xf4){n=3;if(a==0xf0)lo=0x90;if(a==0xf4)hi=0x8f;}
      else return false;
      if(n>s.size()-i)return false;
      const auto first=static_cast<uint8_t>(s[i++]);
      if(first<lo || first>hi)return false;
      for(unsigned j=1;j<n;++j){const auto b=static_cast<uint8_t>(s[i++]);if(b<0x80 || b>0xbf)return false;}
    }
    return true;
  }
  void string(Text s) {
    if(!ok_)return;
    if(!utf8(s)){ok_=false;return;}
    put("\"");
    size_t begin=0;
    constexpr char hex[]="0123456789ABCDEF";
    for(size_t i=0;i<s.size() && ok_;++i){
      const auto ch=static_cast<uint8_t>(s[i]);
      if(ch>=32 && ch!='"' && ch!='\\')continue;
      put(s.substr(begin,i-begin));
      if(ch=='"' || ch=='\\'){char esc[2]={'\\',char(ch)};put(Text(esc,2));}
      else {char esc[6]={'\\','u','0','0',hex[ch>>4],hex[ch&15]};put(Text(esc,6));}
      begin=i+1;
    }
    put(s.substr(begin));put("\"");
  }
  void nullable_text(Text s){if(s.empty())put("null");else string(s);}
  void value(Text s){string(s);}
  void value(bool v){put(v?"true":"false");}
  void value(uint64_t v){
    char buf[32];const int n=std::snprintf(buf,sizeof(buf),"%llu",static_cast<unsigned long long>(v));
    if(n<=0 || size_t(n)>=sizeof(buf)){ok_=false;return;}put(Text(buf,size_t(n)));
  }
  void value(int32_t v){
    char buf[24];const int n=std::snprintf(buf,sizeof(buf),"%ld",static_cast<long>(v));
    if(n<=0 || size_t(n)>=sizeof(buf)){ok_=false;return;}put(Text(buf,size_t(n)));
  }
  void value(double v){
    if(!std::isfinite(v)){ok_=false;return;}
    char buf[48];const int n=std::snprintf(buf,sizeof(buf),"%.17g",v);
    if(n<=0 || size_t(n)>=sizeof(buf)){ok_=false;return;}
    // Refuse locale-dependent non-JSON decimal separators.
    for(int i=0;i<n;++i){const char c=buf[i];if(!((c>='0'&&c<='9')||c=='.'||c=='-'||c=='+'||c=='e'||c=='E')){ok_=false;return;}}
    put(Text(buf,size_t(n)));
  }
  void suffix(Text unit,State state,Text method,Text reason){
    put(",\"unit\":");nullable_text(unit);
    put(",\"state\":");string(state_name(state));
    put(",\"method\":");nullable_text(method);
    put(",\"reason\":");nullable_text(reason);put("}");
  }
  template<class T> void field(const Field<T>& f,Text unit){
    put("{\"value\":");
    if(const auto* v=f.value())value(*v);else put("null");
    suffix(unit,f.state(),f.method(),f.reason());
  }
  void missing(Text unit,Text reason){
    put("{\"value\":null");suffix(unit,State::not_recorded,{},reason);
  }
  void raw(const RxRawView& r){
    if(r.kind()==EvidenceKind::none){missing({},"raw_not_available");return;}
    put("{\"value\":");
    if(r.kind()==EvidenceKind::signed_pulses_us){
      put("[");for(size_t i=0;i<r.count()&&ok_;++i){if(i)put(",");value(r.pulses()[i]);}put("]");
    }else{
      constexpr char hex[]="0123456789ABCDEF";
      put("\"");for(size_t i=0;i<r.count()&&ok_;++i){const uint8_t b=r.bytes()[i];char pair[2]={hex[b>>4],hex[b&15]};put(Text(pair,2));}put("\"");
    }
    suffix({},State::reported,"typed_raw_view",{});
  }
};

// Input must have passed common finalization. Do not silently fill or
// reinterpret missing measurements in the presentation layer.
struct CaptureExportInfo {
  Field<Text> category,raw_state,reason,decode_state;
};
// Missing RAW is a retained event observation, not an accepted acquisition.
inline bool serialize_capture_json(const RxCapture& c,JsonWrite write,void* context,
                                   const CaptureExportInfo* info=nullptr){
  const bool absent=c.raw.kind()==EvidenceKind::none && info &&
    info->raw_state.value() && *info->raw_state.value()!="retained" &&
    info->reason.value();
  if(absent){
    if(!c.identity.capture_id.value() || !c.identity.boot_id.value() ||
       !c.identity.event_sequence.value() || !c.identity.radio_id.value())return false;
  }else if(check_capture(c)!=CaptureCheck::ok || !c.raw_metadata.evidence_kind.value() ||
     !c.raw_metadata.count.value() || !c.raw_metadata.count_unit.value() ||
     (c.raw.kind()!=EvidenceKind::signed_pulses_us && !c.raw_metadata.bit_count.value()))return false;
  RxJsonWriter w(write,context);
  w.put("{\"schema\":\"rflink-rx-capture-v2\"");
  w.put(",\"identity\":{");
  w.put("\"capture_id\":"); w.field(c.identity.capture_id,{});
  w.put(",\"device_scope\":"); w.field(c.identity.device_scope,{});
  w.put(",\"boot_id\":"); w.field(c.identity.boot_id,{});
  w.put(",\"radio_id\":"); w.field(c.identity.radio_id,{});
  w.put(",\"capture_sequence\":"); w.field(c.identity.capture_sequence,{});
  w.put(",\"event_sequence\":"); w.field(c.identity.event_sequence,{});
  w.put(",\"rx_epoch\":"); w.field(c.identity.rx_epoch,{});
  w.put(",\"profile_id\":"); w.field(c.identity.profile_id,{});
  w.put(",\"profile_revision\":"); w.field(c.identity.profile_revision,{});
  w.put(",\"correlation_id\":"); w.field(c.identity.correlation_id,{});
  w.put(",\"callback_sequence\":"); w.field(c.identity.callback_sequence,{});
  w.put("}");
  w.put(",\"rf\":{");
  w.put("\"frequency_hz\":"); w.field(c.rf.frequency_hz,"Hz");
  w.put(",\"modulation\":"); w.field(c.rf.modulation,{});
  w.put(",\"bandwidth_hz\":"); w.field(c.rf.bandwidth_hz,"Hz");
  w.put(",\"data_rate_bps\":"); w.field(c.rf.data_rate_bps,"bit/s");
  w.put(",\"deviation_hz\":"); w.field(c.rf.deviation_hz,"Hz");
  w.put(",\"transport\":"); w.field(c.rf.transport,{});
  w.put(",\"profile_snapshot_ref\":"); w.field(c.rf.profile_snapshot_ref,{});
  w.put(",\"actual_frequency_hz\":"); w.field(c.rf.actual_frequency_hz,"Hz");
  w.put("}");
  w.put(",\"time\":{");
  w.put("\"start_us\":"); w.field(c.time.start_us,"us");
  w.put(",\"end_us\":"); w.field(c.time.end_us,"us");
  w.put(",\"duration_us\":"); w.field(c.time.duration_us,"us");
  w.put(",\"observed_at_us\":"); w.field(c.time.observed_at_us,"us");
  w.put(",\"utc_timestamp\":"); w.field(c.time.utc_timestamp,{});
  w.put(",\"utc_timestamp_ms\":"); w.field(c.time.utc_timestamp_ms,"ms");
  w.put(",\"time_basis\":"); w.field(c.time.time_basis,{});
  w.put(",\"accuracy_us\":"); w.field(c.time.accuracy_us,"us");
  w.put(",\"clock_sync_state\":"); w.field(c.time.clock_sync_state,{});
  w.put("}");
  w.put(",\"quality\":{");
  w.put("\"rssi_last_dbm\":"); w.field(c.quality.rssi_last_dbm,"dBm");
  w.put(",\"rssi_min_dbm\":"); w.field(c.quality.rssi_min_dbm,"dBm");
  w.put(",\"rssi_max_dbm\":"); w.field(c.quality.rssi_max_dbm,"dBm");
  w.put(",\"rssi_mean_dbm\":"); w.field(c.quality.rssi_mean_dbm,"dBm");
  w.put(",\"rssi_sample_count\":"); w.field(c.quality.rssi_sample_count,"samples");
  w.put(",\"rssi_missed_samples\":"); w.field(c.quality.rssi_missed_samples,"samples");
  w.put(",\"first_sample_us\":"); w.field(c.quality.first_sample_us,"us");
  w.put(",\"last_sample_us\":"); w.field(c.quality.last_sample_us,"us");
  w.put(",\"sample_coverage\":"); w.field(c.quality.sample_coverage,"ratio");
  w.put(",\"max_sample_gap_us\":"); w.field(c.quality.max_sample_gap_us,"us");
  w.put(",\"rssi_offset_db\":"); w.field(c.quality.rssi_offset_db,"dB");
  w.put(",\"calibration_state\":"); w.field(c.quality.calibration_state,{});
  w.put(",\"carrier_sample_count\":"); w.field(c.quality.carrier_sample_count,"samples");
  w.put(",\"carrier_high_count\":"); w.field(c.quality.carrier_high_count,"samples");
  w.put(",\"carrier_state\":"); w.field(c.quality.carrier_state,{});
  w.put(",\"noise_floor_dbm\":"); w.field(c.quality.noise_floor_dbm,"dBm");
  w.put(",\"noise_sample_count\":"); w.field(c.quality.noise_sample_count,"samples");
  w.put(",\"noise_age_us\":"); w.field(c.quality.noise_age_us,"us");
  w.put(",\"snr_estimate_db\":"); w.field(c.quality.snr_estimate_db,"dB");
  w.put(",\"lqi\":"); w.field(c.quality.lqi,{});
  w.put(",\"frequency_offset_hz\":"); w.field(c.quality.frequency_offset_hz,"Hz");
  w.put(",\"hardware_crc_state\":"); w.field(c.quality.hardware_crc_state,{});
  w.put("}");
  w.put(",\"raw\":{");
  w.put("\"evidence_kind\":"); w.field(c.raw_metadata.evidence_kind,{});
  w.put(",\"original_format\":"); w.field(c.raw_metadata.original_format,{});
  w.put(",\"capture_phase\":"); w.field(c.raw_metadata.capture_phase,{});
  w.put(",\"data\":");
  if(absent){w.put("{\"value\":null");w.suffix({},*info->raw_state.value()=="invalid"?State::invalid:State::unavailable,{},*info->reason.value());}
  else w.raw(c.raw);
  w.put(",\"count\":"); w.field(c.raw_metadata.count,{});
  w.put(",\"count_unit\":"); w.field(c.raw_metadata.count_unit,{});
  w.put(",\"bit_count\":"); w.field(c.raw_metadata.bit_count,"bits");
  w.put(",\"bit_order\":"); w.field(c.raw_metadata.bit_order,{});
  w.put(",\"polarity\":"); w.field(c.raw_metadata.polarity,{});
  w.put(",\"payload_hash\":"); w.field(c.raw_metadata.payload_hash,{});
  w.put(",\"hash_algorithm\":"); w.field(c.raw_metadata.hash_algorithm,{});
  w.put(",\"source_offset\":"); w.field(c.raw_metadata.source_offset,{});
  w.put(",\"source_offset_unit\":"); w.field(c.raw_metadata.source_offset_unit,{});
  w.put(",\"trigger_offset\":"); w.field(c.raw_metadata.trigger_offset,{});
  w.put(",\"trigger_offset_unit\":"); w.field(c.raw_metadata.trigger_offset_unit,{});
  w.put(",\"window_boundary_method\":"); w.field(c.raw_metadata.window_boundary_method,{});
  w.put(",\"prehistory\":"); w.field(c.raw_metadata.prehistory,{});
  w.put(",\"posthistory\":"); w.field(c.raw_metadata.posthistory,{});
  w.put("}");
  w.put(",\"observation\":{");
  w.put("\"timing_stats\":"); w.missing({},"downstream_not_attached");
  w.put(",\"short_pulse_stats\":"); w.missing({},"downstream_not_attached");
  w.put(",\"constant_run_stats\":"); w.missing({},"downstream_not_attached");
  w.put(",\"transitions\":"); w.missing({},"downstream_not_attached");
  w.put(",\"balance\":"); w.missing("ratio","downstream_not_attached");
  w.put(",\"candidate_bit_patterns\":"); w.missing({},"downstream_not_attached");
  w.put(",\"frame_candidates\":"); w.missing({},"downstream_not_attached");
  w.put(",\"repeat_groups\":"); w.missing({},"downstream_not_attached");
  w.put(",\"related_capture_ids\":"); w.missing({},"downstream_not_attached");
  w.put(",\"confidence\":"); w.missing({},"downstream_not_attached");
  w.put(",\"algorithm_version\":"); w.missing({},"downstream_not_attached");
  w.put("}");
  w.put(",\"integrity\":{");
  w.put("\"capture_state\":"); w.field(c.integrity.capture_state,{});
  w.put(",\"frame_state\":"); w.field(c.integrity.frame_state,{});
  w.put(",\"termination_reason\":"); w.field(c.integrity.termination_reason,{});
  w.put(",\"saturation\":"); w.field(c.integrity.saturation,{});
  w.put(",\"truncation\":"); w.field(c.integrity.truncation,{});
  w.put(",\"gap_before\":"); w.field(c.integrity.gap_before,{});
  w.put(",\"gap_within\":"); w.field(c.integrity.gap_within,{});
  w.put(",\"dropped_units\":"); w.field(c.integrity.dropped_units,{});
  w.put(",\"dropped_unit\":"); w.field(c.integrity.dropped_unit,{});
  w.put(",\"original_evidence_complete\":"); w.field(c.integrity.original_evidence_complete,{});
  w.put(",\"acquisition_error\":"); w.field(c.integrity.acquisition_error,{});
  w.put(",\"filter_outcome\":"); w.field(c.integrity.filter_outcome,{});
  w.put("}");
  w.put(",\"decode\":{");
  w.put("\"state\":"); if(info)w.field(info->decode_state,{});else w.missing({},"downstream_not_attached");
  w.put(",\"decoder_ids\":"); w.missing({},"downstream_not_attached");
  w.put(",\"decoder_versions\":"); w.missing({},"downstream_not_attached");
  w.put(",\"attempts\":"); w.missing({},"downstream_not_attached");
  w.put(",\"attempt_coverage\":"); w.missing({},"downstream_not_attached");
  w.put(",\"attempts_truncated\":"); w.missing({},"downstream_not_attached");
  w.put(",\"framing_verification\":"); w.missing({},"downstream_not_attached");
  w.put(",\"length_verification\":"); w.missing({},"downstream_not_attached");
  w.put(",\"checksum_verification\":"); w.missing({},"downstream_not_attached");
  w.put(",\"repetition_verification\":"); w.missing({},"downstream_not_attached");
  w.put(",\"protocol\":"); w.missing({},"downstream_not_attached");
  w.put(",\"device_identity\":"); w.missing({},"downstream_not_attached");
  w.put(",\"candidate_count\":"); w.missing({},"downstream_not_attached");
  w.put(",\"recognized_message_count\":"); w.missing({},"downstream_not_attached");
  w.put("}");
  w.put(",\"retention\":{");
  w.put("\"category\":"); if(info)w.field(info->category,{});else w.missing({},"downstream_not_attached");
  w.put(",\"raw_state\":"); if(info)w.field(info->raw_state,{});else w.missing({},"downstream_not_attached");
  w.put(",\"reason\":"); if(info)w.field(info->reason,{});else w.missing({},"downstream_not_attached");
  w.put(",\"detail_link\":"); w.missing({},"downstream_not_attached");
  w.put(",\"rule_version\":"); w.missing({},"downstream_not_attached");
  w.put(",\"export_snapshot_ref\":"); w.missing({},"downstream_not_attached");
  w.put("}");
  w.put("}");return w.good();
}

inline bool serialize_health_json(const RxHealth& c,JsonWrite write,void* context){
  RxJsonWriter w(write,context);
  w.put("{\"schema\":\"rflink-rx-health-v1\"");
  w.put(",\"identity\":{");
  w.put("\"device_scope\":"); w.field(c.identity.device_scope,{});
  w.put(",\"boot_id\":"); w.field(c.identity.boot_id,{});
  w.put(",\"radio_id\":"); w.field(c.identity.radio_id,{});
  w.put(",\"rx_epoch\":"); w.field(c.identity.rx_epoch,{});
  w.put(",\"profile_id\":"); w.field(c.identity.profile_id,{});
  w.put(",\"profile_revision\":"); w.field(c.identity.profile_revision,{});
  w.put(",\"present\":"); w.field(c.identity.present,{});
  w.put(",\"listening\":"); w.field(c.identity.listening,{});
  w.put(",\"operation_state\":"); w.field(c.identity.operation_state,{});
  w.put(",\"part_number\":"); w.field(c.identity.part_number,{});
  w.put(",\"version\":"); w.field(c.identity.version,{});
  w.put(",\"readback_verified\":"); w.field(c.identity.readback_verified,{});
  w.put(",\"snapshot_us\":"); w.field(c.identity.snapshot_us,"us");
  w.put(",\"counter_scope\":"); w.field(c.identity.counter_scope,{});
  w.put(",\"counter_reset_us\":"); w.field(c.identity.counter_reset_us,"us");
  w.put("}");
  w.put(",\"rf\":{");
  w.put("\"frequency_hz\":"); w.field(c.rf.frequency_hz,"Hz");
  w.put(",\"modulation\":"); w.field(c.rf.modulation,{});
  w.put(",\"bandwidth_hz\":"); w.field(c.rf.bandwidth_hz,"Hz");
  w.put(",\"data_rate_bps\":"); w.field(c.rf.data_rate_bps,"bit/s");
  w.put(",\"deviation_hz\":"); w.field(c.rf.deviation_hz,"Hz");
  w.put(",\"transport\":"); w.field(c.rf.transport,{});
  w.put(",\"profile_snapshot_ref\":"); w.field(c.rf.profile_snapshot_ref,{});
  w.put(",\"spi_clock_hz\":"); w.field(c.rf.spi_clock_hz,"Hz");
  w.put(",\"board_profile_hash\":"); w.field(c.rf.board_profile_hash,{});
  w.put("}");
  w.put(",\"acquisition\":{");
  w.put("\"captures\":"); w.field(c.acquisition.captures,"captures");
  w.put(",\"complete_windows\":"); w.field(c.acquisition.complete_windows,"captures");
  w.put(",\"incomplete_windows\":"); w.field(c.acquisition.incomplete_windows,"captures");
  w.put(",\"bytes_received\":"); w.field(c.acquisition.bytes_received,"bytes");
  w.put(",\"bits_received\":"); w.field(c.acquisition.bits_received,"bits");
  w.put(",\"pulses_received\":"); w.field(c.acquisition.pulses_received,"pulses");
  w.put(",\"symbols_received\":"); w.field(c.acquisition.symbols_received,"symbols");
  w.put(",\"activity_periods\":"); w.field(c.acquisition.activity_periods,"periods");
  w.put(",\"receiver_errors\":"); w.field(c.acquisition.receiver_errors,"events");
  w.put(",\"hardware_overflows\":"); w.field(c.acquisition.hardware_overflows,"events");
  w.put(",\"saturated_captures\":"); w.field(c.acquisition.saturated_captures,"captures");
  w.put(",\"dropped_bytes\":"); w.field(c.acquisition.dropped_bytes,"bytes");
  w.put(",\"dropped_bits\":"); w.field(c.acquisition.dropped_bits,"bits");
  w.put(",\"dropped_captures\":"); w.field(c.acquisition.dropped_captures,"captures");
  w.put(",\"queue_drops\":"); w.field(c.acquisition.queue_drops,"events");
  w.put(",\"rearm_successes\":"); w.field(c.acquisition.rearm_successes,"events");
  w.put(",\"rearm_failures\":"); w.field(c.acquisition.rearm_failures,"events");
  w.put(",\"discontinuities\":"); w.field(c.acquisition.discontinuities,"events");
  w.put(",\"last_gap_reason\":"); w.field(c.acquisition.last_gap_reason,{});
  w.put(",\"restarts\":"); w.field(c.acquisition.restarts,"events");
  w.put(",\"restore_failures\":"); w.field(c.acquisition.restore_failures,"events");
  w.put(",\"listening_interruptions\":"); w.field(c.acquisition.listening_interruptions,"events");
  w.put(",\"listening_interruption_us\":"); w.field(c.acquisition.listening_interruption_us,"us");
  w.put("}");
  w.put(",\"scheduling\":{");
  w.put("\"queue_used\":"); w.field(c.scheduling.queue_used,{});
  w.put(",\"queue_capacity\":"); w.field(c.scheduling.queue_capacity,{});
  w.put(",\"queue_peak\":"); w.field(c.scheduling.queue_peak,{});
  w.put(",\"queue_unit\":"); w.field(c.scheduling.queue_unit,{});
  w.put(",\"buffer_used_bytes\":"); w.field(c.scheduling.buffer_used_bytes,"bytes");
  w.put(",\"buffer_capacity_bytes\":"); w.field(c.scheduling.buffer_capacity_bytes,"bytes");
  w.put(",\"buffer_peak_bytes\":"); w.field(c.scheduling.buffer_peak_bytes,"bytes");
  w.put(",\"poll_count\":"); w.field(c.scheduling.poll_count,"events");
  w.put(",\"max_poll_gap_us\":"); w.field(c.scheduling.max_poll_gap_us,"us");
  w.put(",\"max_service_us\":"); w.field(c.scheduling.max_service_us,"us");
  w.put(",\"spi_errors\":"); w.field(c.scheduling.spi_errors,"events");
  w.put(",\"spi_timeouts\":"); w.field(c.scheduling.spi_timeouts,"events");
  w.put(",\"spi_contention\":"); w.field(c.scheduling.spi_contention,"events");
  w.put(",\"fifo_deadline_risks\":"); w.field(c.scheduling.fifo_deadline_risks,"events");
  w.put(",\"worker_wakeups\":"); w.field(c.scheduling.worker_wakeups,"events");
  w.put(",\"worker_coalesced_wakeups\":"); w.field(c.scheduling.worker_coalesced_wakeups,"events");
  w.put(",\"stack_free_min_bytes\":"); w.field(c.scheduling.stack_free_min_bytes,"bytes");
  w.put(",\"max_sample_read_us\":"); w.field(c.scheduling.max_sample_read_us,"us");
  w.put("}");
  w.put(",\"quality_scope\":{");
  w.put("\"scope\":"); w.field(c.quality_scope.scope,{});
  w.put(",\"start_us\":"); w.field(c.quality_scope.start_us,"us");
  w.put(",\"end_us\":"); w.field(c.quality_scope.end_us,"us");
  w.put("}");
  w.put(",\"processing\":{");
  w.put("\"examined_captures\":"); w.field(c.processing.examined_captures,"captures");
  w.put(",\"skipped_captures\":"); w.field(c.processing.skipped_captures,"captures");
  w.put(",\"candidate_count\":"); w.field(c.processing.candidate_count,{});
  w.put(",\"recognized_message_count\":"); w.field(c.processing.recognized_message_count,"messages");
  w.put(",\"ambiguous_count\":"); w.field(c.processing.ambiguous_count,{});
  w.put(",\"rejected_count\":"); w.field(c.processing.rejected_count,{});
  w.put(",\"duplicate_observations\":"); w.field(c.processing.duplicate_observations,{});
  w.put(",\"confirmed_repeats\":"); w.field(c.processing.confirmed_repeats,{});
  w.put(",\"decoder_coverage\":"); w.field(c.processing.decoder_coverage,{});
  w.put("}");
  w.put(",\"retention\":{");
  w.put("\"raw_capacity\":"); w.field(c.retention.raw_capacity,"records");
  w.put(",\"raw_used\":"); w.field(c.retention.raw_used,"records");
  w.put(",\"raw_peak\":"); w.field(c.retention.raw_peak,"records");
  w.put(",\"raw_overwrites\":"); w.field(c.retention.raw_overwrites,"records");
  w.put(",\"signal_capacity\":"); w.field(c.retention.signal_capacity,"records");
  w.put(",\"signal_used\":"); w.field(c.retention.signal_used,"records");
  w.put(",\"signal_peak\":"); w.field(c.retention.signal_peak,"records");
  w.put(",\"signal_overwrites\":"); w.field(c.retention.signal_overwrites,"records");
  w.put(",\"noise_used\":"); w.field(c.retention.noise_used,"records");
  w.put(",\"noise_overwrites\":"); w.field(c.retention.noise_overwrites,"records");
  w.put(",\"sampled_out\":"); w.field(c.retention.sampled_out,"records");
  w.put(",\"detail_evictions\":"); w.field(c.retention.detail_evictions,"records");
  w.put(",\"rejected_saves\":"); w.field(c.retention.rejected_saves,"records");
  w.put(",\"detail_bytes_used\":"); w.field(c.retention.detail_bytes_used,"bytes");
  w.put(",\"detail_missing\":"); w.field(c.retention.detail_missing,"records");
  w.put("}");
  w.put(",\"quality\":{");
  w.put("\"rssi_last_dbm\":"); w.field(c.quality.rssi_last_dbm,"dBm");
  w.put(",\"rssi_min_dbm\":"); w.field(c.quality.rssi_min_dbm,"dBm");
  w.put(",\"rssi_max_dbm\":"); w.field(c.quality.rssi_max_dbm,"dBm");
  w.put(",\"rssi_mean_dbm\":"); w.field(c.quality.rssi_mean_dbm,"dBm");
  w.put(",\"rssi_sample_count\":"); w.field(c.quality.rssi_sample_count,"samples");
  w.put(",\"rssi_missed_samples\":"); w.field(c.quality.rssi_missed_samples,"samples");
  w.put(",\"first_sample_us\":"); w.field(c.quality.first_sample_us,"us");
  w.put(",\"last_sample_us\":"); w.field(c.quality.last_sample_us,"us");
  w.put(",\"sample_coverage\":"); w.field(c.quality.sample_coverage,"ratio");
  w.put(",\"max_sample_gap_us\":"); w.field(c.quality.max_sample_gap_us,"us");
  w.put(",\"rssi_offset_db\":"); w.field(c.quality.rssi_offset_db,"dB");
  w.put(",\"calibration_state\":"); w.field(c.quality.calibration_state,{});
  w.put(",\"carrier_sample_count\":"); w.field(c.quality.carrier_sample_count,"samples");
  w.put(",\"carrier_high_count\":"); w.field(c.quality.carrier_high_count,"samples");
  w.put(",\"carrier_state\":"); w.field(c.quality.carrier_state,{});
  w.put(",\"noise_floor_dbm\":"); w.field(c.quality.noise_floor_dbm,"dBm");
  w.put(",\"noise_sample_count\":"); w.field(c.quality.noise_sample_count,"samples");
  w.put(",\"noise_age_us\":"); w.field(c.quality.noise_age_us,"us");
  w.put(",\"snr_estimate_db\":"); w.field(c.quality.snr_estimate_db,"dB");
  w.put(",\"lqi\":"); w.field(c.quality.lqi,{});
  w.put(",\"frequency_offset_hz\":"); w.field(c.quality.frequency_offset_hz,"Hz");
  w.put(",\"hardware_crc_state\":"); w.field(c.quality.hardware_crc_state,{});
  w.put("}");
  w.put("}");return w.good();
}
} // namespace rflink::universal
