#include "rflink_native_decoder.hpp"
#include "rflink_433_weather_rx.hpp"
#include "rflink_itho_codec.hpp"
#include "rflink_ramses_codec.hpp"
#include <vector>
#include <algorithm>
#include <iterator>
namespace rflink {
bool NativeDecoder::install_user_library(const UserLibrary& library,std::string& error) {
  const bool installed=user_runtime_.install(library,error);
  if(installed)user_decoders_enabled_.store(static_cast<uint8_t>(user_runtime_.enabled_count()),
                                          std::memory_order_release);
  return installed;
}

void NativeDecoder::record_event(RadioId radio,EventKind kind,size_t count,uint16_t command,
                                 bool overlapping,const int32_t* pulses,
                                 const uint8_t* packet,uint32_t frequency_hz,
                                 const RxPacketMetadata* quality){
 const auto clock=uptime_provider_.load(std::memory_order_relaxed);
 const uint32_t ms=clock?clock():0;
 uint32_t seq=0;
 {
   std::lock_guard<std::mutex> lock(events_lock_);
   seq=++event_sequence_;
   events_[(seq-1)%kRecentEventCapacity]={seq,ms,radio,kind,static_cast<uint16_t>(count),command,overlapping};
   if(event_used_<kRecentEventCapacity)++event_used_;
 }
 // A separate, bounded PSRAM ring retains v0.6.6-style raw data. Copy
 // synchronously on the RX worker, before its RMT/FIFO buffers are reused.
 if(raw_history_){
   if(pulses)raw_history_->save_pulses(seq,ms,radio,frequency_hz,pulses,count);
   else if(packet)raw_history_->save_packet(seq,ms,radio,frequency_hz,packet,count,
                                            quality?*quality:RxPacketMetadata{});
 }
 // Detail evidence is copied while the RX worker still owns its input.
 // This callback must never allocate or block on HTTP/network operations.
 if(detail_observer_ && (pulses || packet))
   detail_observer_(detail_ctx_,radio,kind,seq,ms,frequency_hz,
                    pulses,packet,count,quality);
 // Keep logging tiny: the event sequence becomes its correlation ID.
 if(observer_)observer_(observer_ctx_,radio,kind,count,command,overlapping,ms,seq);
}
size_t NativeDecoder::recent_events(RxRecentEvent* out,size_t max_count) const {
 if(!out || max_count==0)return 0;
 std::lock_guard<std::mutex> lock(events_lock_);
 const size_t n=std::min(event_used_,max_count);
 for(size_t i=0;i<n;++i){
   const size_t ix=(event_sequence_-n+i)%kRecentEventCapacity;
   out[i]=events_[ix];
 }
 return n;
}

// Protocol-specific parsing stays in the existing codecs. Only successful
// observations populate result strings/fields; existing codec scratch is unchanged.
static DecodeResult matched(const NativeDecoderConfig& codec,DecodeIntegrity integrity,
                            const char* type) {
 DecodeResult result{};
 result.valid=true;result.verdict=DecodeVerdict::matched;result.integrity=integrity;
 result.protocol=codec.id;result.device_type=type;
 return result;
}
static void field(DecodeResult& result,const char* key,int value,const char* unit=""){
 result.fields.push_back({key,std::to_string(value),unit});
}
static DecodeResult rejected(DecodeVerdict verdict){
 DecodeResult result{};result.verdict=verdict;return result;
}
static DecodeResult ramses_result(const rflink_ramses_ii::Frame& frame) {
 auto result=matched(kRamsesDecoder,DecodeIntegrity::checksum,"hvac");
 result.diagnostic_code=frame.command;
 field(result,"command",frame.command);
 uint8_t mode=0;
 if(rflink_ramses_ii::extractMode(frame,mode))field(result,"mode",mode);
 // Address roles differ; a checksum does not establish a stable device ID.
 return result;
}
void NativeDecoder::on_capture(const universal::RxCapture& c) {
 using namespace universal;
 capture_inputs_.fetch_add(1,std::memory_order_relaxed);
 const auto* id=c.identity.radio_id.value();
 const auto* hz=c.rf.frequency_hz.value();
 const auto* phase=c.raw_metadata.capture_phase.value();
 if(!id || *id>=3 || !hz || !*hz || *hz>UINT32_MAX || !phase ||
    c.raw.kind()==EvidenceKind::none){
   publish_result(c,rejected(DecodeVerdict::rejected));return;
 }
 if(c.raw.kind()==EvidenceKind::fifo_bytes && *phase=="carrier_associated_window"){
   stream_inputs_.fetch_add(1,std::memory_order_relaxed);
   if(kRamsesWindowInput.accepts(c))decode_stream(c);
   else publish_result(c,rejected(DecodeVerdict::unsupported));
   return;
 }
 if(c.raw.kind()==EvidenceKind::signed_pulses_us && *phase=="filtered_pulses"){
   publish_result(c,decode_pulses(c));return;
 }
 if(kIthoDecoder.input.accepts(c) || kRamsesDecoder.input.accepts(c)){
   RxPacketMetadata q{};
   const auto* r=c.quality.rssi_last_dbm.value();
   const auto* l=c.quality.lqi.value();
   const auto* f=c.quality.frequency_offset_hz.value();
   if(r && l && f && *r>=-16384 && *r<=16383.5 && *l<=255 &&
      *f>=INT32_MIN && *f<=INT32_MAX){
     q.has_quality=true;q.rssi_dbm_x2=static_cast<int16_t>(*r*2);
     q.lqi=static_cast<uint8_t>(*l);q.frequency_offset_hz=static_cast<int32_t>(*f);
   }
   publish_result(c,decode_packet(c),&q);return;
 }
 // Preserve the legacy rejected count for unsupported non-stream inputs.
 rejected_.fetch_add(1,std::memory_order_relaxed);
 publish_result(c,rejected(DecodeVerdict::unsupported));
}
void NativeDecoder::decode_stream(const universal::RxCapture& capture) {
 // Only the normal RF polarity is enabled: it is the observed profile.
 // Each success is independently UART/Manchester/length/checksum validated.
 // A complete RAW window may contain zero, one or several RF telegrams.
 const auto* epoch=capture.identity.rx_epoch.value();
 const auto* offset=capture.raw_metadata.source_offset.value();
 const auto* unit=capture.raw_metadata.source_offset_unit.value();
 const auto* gap=capture.integrity.gap_within.value();
 auto& previous=stream_cursor_[*capture.identity.radio_id.value()];
 if(gap && *gap){
   previous={};publish_result(capture,rejected(DecodeVerdict::rejected));return;
 }
 const bool known=epoch && offset && unit && *unit=="bytes" &&
   *offset<=(UINT64_MAX-capture.raw.count()*8u)/8u;
 const uint64_t base=known?*offset*8u:0;
 if(!known || !previous.known || previous.epoch!=*epoch)previous={};
 size_t cursor=0;
 if(known && previous.known && previous.end_bit>base)
   cursor=static_cast<size_t>(std::min<uint64_t>(previous.end_bit-base,capture.raw.count()*8u));
 bool found=false;
 rflink_ramses_ii::Frame frame;
 while(rflink_ramses_ii::nextPackedFrame(capture.raw.bytes(),capture.raw.count(),cursor,frame)){
   found=true;
   if(known)previous={*epoch,base+cursor,true};
   publish_result(capture,ramses_result(frame));
 }
 if(!found)publish_result(capture,DecodeResult{});
}
DecodeResult NativeDecoder::decode_packet(const universal::RxCapture& capture) {
 const auto* bytes=capture.raw.bytes();
 const auto count=capture.raw.count();
 packet_inputs_.fetch_add(1,std::memory_order_relaxed);
 static const uint8_t prefix[]={0x00,0xB3,0x2A,0xAB,0x2A};
 const bool possible=std::equal(std::begin(prefix),std::end(prefix),bytes);
 if(possible){
   rflink_ramses_ii::Frame ramses;
   const bool is_ramses=rflink_ramses_ii::decodePacked(bytes,count,ramses);
   itho::Decoded itho_frame;
   const std::vector<uint8_t> packet(bytes,bytes+count);
   const bool is_itho=itho::decode_packet(packet,itho_frame) && itho_frame.valid;
   // Preserve the established RAMSES precedence; expose the collision.
   if(is_ramses){
     auto result=ramses_result(ramses);
     result.overlapping=is_itho;
     return result;
   }
   if(is_itho){
     // The existing Itho receive codec checks structure, not the checksum.
     auto result=matched(kIthoDecoder,DecodeIntegrity::structural,"hvac");
     const auto& id=itho_frame.source_id;
     result.identity_key=std::to_string((uint32_t(id[0])<<16)|(uint32_t(id[1])<<8)|id[2]);
     switch(itho_frame.type){
       case itho::MessageType::SPEED: result.action="speed";field(result,"speed",itho_frame.speed);break;
       case itho::MessageType::TIMER: result.action="timer";field(result,"timer",itho_frame.timer_minutes,"min");break;
       case itho::MessageType::UNIT_SPEED: field(result,"fan",itho_frame.fan_percent,"%");break;
       case itho::MessageType::HUMIDITY: field(result,"humidity",itho_frame.humidity_percent,"%");break;
       default: break;
     }
     return result;
   }
 }
 DecodeResult result{};
 if(user_runtime_.match_capture(capture,result)!=UserRxOutcome::none)return result;
 result.diagnostic_code=possible?2:1;
 return result;
}
DecodeResult NativeDecoder::decode_pulses(const universal::RxCapture& capture) {
 const auto* durations_us=capture.raw.pulses();
 const auto count=capture.raw.count();
 if(!durations_us || count<2 || count>1024)return rejected(DecodeVerdict::rejected);
 const auto slot=static_cast<uint8_t>(*capture.identity.radio_id.value());
 const auto frequency_hz=static_cast<uint32_t>(*capture.rf.frequency_hz.value());
 if(slot==0)pulses_a_.fetch_add(1,std::memory_order_relaxed);
 else if(slot==1)pulses_b_.fetch_add(1,std::memory_order_relaxed);
 DecodeResult result{};
 const auto outcome=user_runtime_.match_capture(capture,result);
 if(outcome==UserRxOutcome::none &&
    (kAcuriteDecoder.input.accepts(capture) || kFineOffsetDecoder.input.accepts(capture))){
   const auto weather=weather433::decode(durations_us,count,frequency_hz);
   if(weather.protocol==weather433::Protocol::acurite_609txc ||
      weather.protocol==weather433::Protocol::fineoffset_wh2){
     const bool ac=weather.protocol==weather433::Protocol::acurite_609txc;
     result=matched(ac?kAcuriteDecoder:kFineOffsetDecoder,DecodeIntegrity::checksum,"weather_sensor");
     result.identity_key=std::to_string(weather.sensor_id);
     field(result,"temperature_tenths",weather.temperature_tenths_c,"0.1 C");
     field(result,"humidity",weather.humidity_percent,"%");
     if(ac)field(result,"battery_low",weather.battery_low?1:0);
   }else if(weather.protocol==weather433::Protocol::ambiguous){
     result.verdict=DecodeVerdict::ambiguous;
     result.integrity=DecodeIntegrity::checksum;
   }
 }
 const auto* epoch=capture.identity.rx_epoch.value();
 if(bool(epoch)!=doorbell_epoch_known_[slot] || (epoch && *epoch!=doorbell_epoch_[slot])){
   doorbell_repeat_[slot]={};
   doorbell_epoch_known_[slot]=bool(epoch);
   doorbell_epoch_[slot]=epoch?*epoch:0;
 }
 const auto frame=result.verdict==DecodeVerdict::none &&
    (kByronDecoder.input.accepts(capture) || kDoorbellDecoder.input.accepts(capture))
    ?doorbell433::decode(durations_us,count,frequency_hz):doorbell433::Frame{};
 const auto clock=uptime_provider_.load(std::memory_order_relaxed);
 const bool repeat=doorbell_repeat_[slot].observe(frame,clock?clock():0,clock!=nullptr);
 if(frame.protocol!=doorbell433::Protocol::none){
   result.verdict=DecodeVerdict::candidate;
   result.integrity=DecodeIntegrity::timing;
   result.protocol=frame.protocol==doorbell433::Protocol::byron_sx?kByronDecoder.id:kDoorbellDecoder.id;
   result.device_type="doorbell";
   result.repeated=repeat;
   // No stable identity or action established by timing alone.
 }
 return result;
}
void NativeDecoder::publish_result(const universal::RxCapture& capture,const DecodeResult& result,
                                   const RxPacketMetadata* quality) {
 // One result per fixed/pulse input; a stream emits one per validated
 // telegram, or a single no-match result. Public logs remain redacted.
 if(result_observer_)result_observer_(result_ctx_,capture,result);
 if(result.verdict==DecodeVerdict::rejected){
   rejected_.fetch_add(1,std::memory_order_relaxed);return;
 }
 if(result.verdict==DecodeVerdict::unsupported){
   unsupported_inputs_.fetch_add(1,std::memory_order_relaxed);return;
 }
 const auto radio=static_cast<RadioId>(*capture.identity.radio_id.value());
 const auto frequency=static_cast<uint32_t>(*capture.rf.frequency_hz.value());
 const auto* phase=capture.raw_metadata.capture_phase.value();
 const bool stream=capture.raw.kind()==universal::EvidenceKind::fifo_bytes &&
   phase && *phase=="carrier_associated_window";
 // RAW windows are already retained by the acquisition consumer; do not
 // duplicate them as packet details or generate an extra noise row.
 if(stream && result.verdict!=DecodeVerdict::matched)return;
 const bool packet=quality!=nullptr;
 EventKind kind=packet?EventKind::unknown_packet:EventKind::raw_pulses;
 uint16_t command=result.diagnostic_code;
 if(result.integrity==DecodeIntegrity::recipe){
   if(result.verdict==DecodeVerdict::matched){
     user_matches_.fetch_add(1,std::memory_order_relaxed);kind=EventKind::user_match;
   }else if(result.verdict==DecodeVerdict::ambiguous){
     user_ambiguous_.fetch_add(1,std::memory_order_relaxed);kind=EventKind::user_ambiguous;
   }
 }else if(result.verdict==DecodeVerdict::matched){
   RecognizedProtocol protocol=RecognizedProtocol::none;
   if(result.protocol==kRamsesDecoder.id){
     kind=EventKind::ramses;protocol=RecognizedProtocol::ramses_ii;
     ramses_.fetch_add(1,std::memory_order_relaxed);
     last_command_.store(command,std::memory_order_relaxed);
     if(result.overlapping)overlap_.fetch_add(1,std::memory_order_relaxed);
   }else if(result.protocol==kIthoDecoder.id){
     kind=EventKind::itho;protocol=RecognizedProtocol::itho_rft;
     itho_.fetch_add(1,std::memory_order_relaxed);
   }else if(result.protocol==kAcuriteDecoder.id){
     kind=EventKind::acurite_609txc;protocol=RecognizedProtocol::acurite_609txc;
     acurite_.fetch_add(1,std::memory_order_relaxed);
   }else if(result.protocol==kFineOffsetDecoder.id){
     kind=EventKind::fineoffset_wh2;protocol=RecognizedProtocol::fineoffset_wh2;
     fineoffset_.fetch_add(1,std::memory_order_relaxed);
   }
   if(protocol!=RecognizedProtocol::none)
     last_protocol_.store(static_cast<uint8_t>(protocol),std::memory_order_relaxed);
 }else if(result.verdict==DecodeVerdict::candidate){
   if(result.protocol==kByronDecoder.id)kind=EventKind::byron_sx_candidate;
   else if(result.protocol==kDoorbellDecoder.id)kind=EventKind::doorbell32_candidate;
   command=result.repeated?1:0;
 }
 if(kind==EventKind::unknown_packet){
   unknown_.fetch_add(1,std::memory_order_relaxed);
   if(command==1)unknown_prefix_.fetch_add(1,std::memory_order_relaxed);
   else if(command==2)unknown_decode_.fetch_add(1,std::memory_order_relaxed);
 }
 record_event(radio,kind,capture.raw.count(),command,
              result.overlapping || kind==EventKind::user_ambiguous,
              capture.raw.pulses(),stream?nullptr:capture.raw.bytes(),frequency,quality);
}
DecodeCounters NativeDecoder::snapshot() const {
 DecodeCounters d{};
 d.packet_inputs=packet_inputs_.load(std::memory_order_relaxed);
 d.capture_inputs=capture_inputs_.load(std::memory_order_relaxed);
 d.stream_inputs=stream_inputs_.load(std::memory_order_relaxed);
 d.unsupported_inputs=unsupported_inputs_.load(std::memory_order_relaxed);
 d.pulse_inputs_43342=pulses_a_.load(std::memory_order_relaxed);
 d.pulse_inputs_43392=pulses_b_.load(std::memory_order_relaxed);
 d.itho_messages=itho_.load(std::memory_order_relaxed);
 d.ramses_messages=ramses_.load(std::memory_order_relaxed);
 d.acurite_609txc_messages=acurite_.load(std::memory_order_relaxed);
 d.fineoffset_wh2_messages=fineoffset_.load(std::memory_order_relaxed);
 d.unknown_packet_inputs=unknown_.load(std::memory_order_relaxed);
 d.unknown_prefix_inputs=unknown_prefix_.load(std::memory_order_relaxed);
 d.unknown_decode_inputs=unknown_decode_.load(std::memory_order_relaxed);
 d.rejected_inputs=rejected_.load(std::memory_order_relaxed);
 d.overlapping_decodes=overlap_.load(std::memory_order_relaxed);
 d.last_protocol=static_cast<RecognizedProtocol>(last_protocol_.load(std::memory_order_relaxed));
 d.last_ramses_command=last_command_.load(std::memory_order_relaxed);
 d.user_rx_matches=user_matches_.load(std::memory_order_relaxed);
 d.user_rx_ambiguous=user_ambiguous_.load(std::memory_order_relaxed);
 d.user_decoders_enabled=user_decoders_enabled_.load(std::memory_order_acquire);
 d.user_library_storage_state=user_library_storage_state_.load(std::memory_order_acquire);
 return d;
}
} // namespace rflink
