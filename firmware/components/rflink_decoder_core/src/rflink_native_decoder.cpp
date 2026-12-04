#include "rflink_native_decoder.hpp"
#include "rflink_433_weather_rx.hpp"
#include "rflink_itho_codec.hpp"
#include "rflink_ramses_codec.hpp"
#include <vector>
#include <algorithm>
namespace rflink {
bool NativeDecoder::install_user_library(const UserLibrary& library,std::string& error) {
  const bool installed=user_runtime_.install(library,error);
  if(installed)user_decoders_enabled_.store(static_cast<uint8_t>(user_runtime_.enabled_count()),
                                          std::memory_order_release);
  return installed;
}

bool NativeDecoder::try_user_packet(const universal::RxCapture& capture,RadioId radio,uint32_t frequency_hz,
                                    const uint8_t* bytes,size_t count,
                                    const RxPacketMetadata& quality) {
  DecodeResult result{};
  const auto outcome=user_runtime_.match_capture(capture,result);
  if(outcome==UserRxOutcome::none)return false;
  if(outcome==UserRxOutcome::match)user_matches_.fetch_add(1,std::memory_order_relaxed);
  else user_ambiguous_.fetch_add(1,std::memory_order_relaxed);
  record_event(radio,outcome==UserRxOutcome::match?EventKind::user_match:EventKind::user_ambiguous,
               count,0,outcome==UserRxOutcome::ambiguous,nullptr,bytes,frequency_hz,&quality);
  return true;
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

void NativeDecoder::on_capture(const universal::RxCapture& c) {
 using namespace universal;
 capture_inputs_.fetch_add(1,std::memory_order_relaxed);
 const auto* id=c.identity.radio_id.value();
 const auto* hz=c.rf.frequency_hz.value();
 const auto* phase=c.raw_metadata.capture_phase.value();
 if(!id || *id>=3 || !hz || !*hz || *hz>UINT32_MAX || !phase ||
    c.raw.kind()==EvidenceKind::none){
   rejected_.fetch_add(1,std::memory_order_relaxed);return;
 }
 const auto radio=static_cast<RadioId>(*id);
 const auto frequency=static_cast<uint32_t>(*hz);
 // FIFO bytes are not automatically framed packets. No old fixed-packet
 // decoder or user recipe may consume an arbitrary streaming window.
 if(c.raw.kind()==EvidenceKind::fifo_bytes && *phase=="carrier_associated_window"){
   stream_inputs_.fetch_add(1,std::memory_order_relaxed);
   unsupported_inputs_.fetch_add(1,std::memory_order_relaxed);
   return; // common capture accepted; framing is a separate future codec
 }
 if(c.raw.kind()==EvidenceKind::signed_pulses_us && *phase=="filtered_pulses"){
   decode_pulses(c,radio,frequency);return;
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
   decode_packet(c,radio,frequency,q);return;
 }
 rejected_.fetch_add(1,std::memory_order_relaxed);
 unsupported_inputs_.fetch_add(1,std::memory_order_relaxed);
}
void NativeDecoder::decode_packet(const universal::RxCapture& capture,RadioId radio,
                                   uint32_t frequency_hz,const RxPacketMetadata& quality) {
 const auto* bytes=capture.raw.bytes();
 const auto count=capture.raw.count();
 packet_inputs_.fetch_add(1, std::memory_order_relaxed);
 // Both protocol families share a preamble; do not classify RF noise as RF messages.
 static const uint8_t prefix[] = {0x00,0xB3,0x2A,0xAB,0x2A};
 bool possible=true;
 for(size_t i=0;i<sizeof(prefix);++i) if(bytes[i]!=prefix[i]){possible=false;break;}
 if (!possible){
   if(try_user_packet(capture,radio,frequency_hz,bytes,count,quality))return;
   unknown_.fetch_add(1,std::memory_order_relaxed);
   unknown_prefix_.fetch_add(1,std::memory_order_relaxed);
   // 1=expected legacy preamble absent. No packet bytes/keys in the log.
   record_event(radio,EventKind::unknown_packet,count,1,false,nullptr,bytes,frequency_hz,&quality);return;
 }
 // Both families may be valid for the very same packet. This is observed
 // with real v0.6.6 RAMSES captures and an Itho speed command. Do not emit two
 // device events: keep the legacy decoder precedence, but count collisions.
 rflink_ramses_ii::Frame ramses;
 const bool is_ramses=rflink_ramses_ii::decodePacked(bytes,count,ramses);
 itho::Decoded itho_frame;
 const std::vector<uint8_t> packet(bytes,bytes+count);
 const bool is_itho=itho::decode_packet(packet,itho_frame) && itho_frame.valid;
 if(is_ramses && is_itho)overlap_.fetch_add(1,std::memory_order_relaxed);
 if(is_ramses){
   ramses_.fetch_add(1,std::memory_order_relaxed);
   last_command_.store(ramses.command,std::memory_order_relaxed);
   last_protocol_.store(static_cast<uint8_t>(RecognizedProtocol::ramses_ii),std::memory_order_relaxed);
   record_event(radio,EventKind::ramses,count,ramses.command,is_itho,nullptr,bytes,frequency_hz,&quality);
   return;
 }
 if(is_itho){
   itho_.fetch_add(1,std::memory_order_relaxed);
   last_protocol_.store(static_cast<uint8_t>(RecognizedProtocol::itho_rft),std::memory_order_relaxed);
   record_event(radio,EventKind::itho,count,0,false,nullptr,bytes,frequency_hz,&quality);
   return;
 }
 if(try_user_packet(capture,radio,frequency_hz,bytes,count,quality))return;
 unknown_.fetch_add(1,std::memory_order_relaxed);
 unknown_decode_.fetch_add(1,std::memory_order_relaxed);
 // 2=legacy preamble present, neither Itho nor RAMSES decoder accepted.
 record_event(radio,EventKind::unknown_packet,count,2,false,nullptr,bytes,frequency_hz,&quality);
}
void NativeDecoder::decode_pulses(const universal::RxCapture& capture,RadioId radio,uint32_t frequency_hz) {
 const auto* durations_us=capture.raw.pulses();
 const auto count=capture.raw.count();
 if (!durations_us || count<2 || count>1024) {
   rejected_.fetch_add(1,std::memory_order_relaxed); return;
 }
 // Legacy counters describe physical radio slots, not decoder eligibility.
 if(radio==RadioId::rf43342)pulses_a_.fetch_add(1,std::memory_order_relaxed);
 else if(radio==RadioId::rf43392)pulses_b_.fetch_add(1,std::memory_order_relaxed);
 DecodeResult decoded{};
 const auto outcome=user_runtime_.match_capture(capture,decoded);
 if(outcome==UserRxOutcome::match)user_matches_.fetch_add(1,std::memory_order_relaxed);
 else if(outcome==UserRxOutcome::ambiguous)user_ambiguous_.fetch_add(1,std::memory_order_relaxed);
 // Built-in v0.6.6 433 MHz weather codecs are receive-only and require
 // valid sensor bounds + CRC/checksum. User RX recipes take precedence.
 // Do not disclose the sensor identity or readings through generic logs.
 rflink::weather433::Measurement weather{};
 if(outcome==UserRxOutcome::none && (kAcuriteDecoder.input.accepts(capture) ||
                                    kFineOffsetDecoder.input.accepts(capture)))
   weather=rflink::weather433::decode(durations_us,count,frequency_hz);
 EventKind kind=EventKind::raw_pulses;
 if(outcome==UserRxOutcome::match)kind=EventKind::user_match;
 else if(outcome==UserRxOutcome::ambiguous)kind=EventKind::user_ambiguous;
 else if(weather.protocol==weather433::Protocol::acurite_609txc){
   acurite_.fetch_add(1,std::memory_order_relaxed);
   last_protocol_.store(static_cast<uint8_t>(RecognizedProtocol::acurite_609txc),
                        std::memory_order_relaxed);
   kind=EventKind::acurite_609txc;
 }else if(weather.protocol==weather433::Protocol::fineoffset_wh2){
   fineoffset_.fetch_add(1,std::memory_order_relaxed);
   last_protocol_.store(static_cast<uint8_t>(RecognizedProtocol::fineoffset_wh2),
                        std::memory_order_relaxed);
   kind=EventKind::fineoffset_wh2;
 }
 // Use existing decoder dispatch; a timing candidate never overrides a
 // checksummed weather match or a user recipe. No claimed device identity.
 uint16_t repeat=0;
 {
   const auto slot=static_cast<uint8_t>(radio);
   const auto* epoch=capture.identity.rx_epoch.value();
   if(bool(epoch)!=doorbell_epoch_known_[slot] || (epoch && *epoch!=doorbell_epoch_[slot])){
     doorbell_repeat_[slot]={};
     doorbell_epoch_known_[slot]=bool(epoch);
     doorbell_epoch_[slot]=epoch?*epoch:0;
   }
   const auto frame=kind==EventKind::raw_pulses &&
     (kByronDecoder.input.accepts(capture) || kDoorbellDecoder.input.accepts(capture))
     ?doorbell433::decode(durations_us,count,frequency_hz):doorbell433::Frame{};
   const auto clock=uptime_provider_.load(std::memory_order_relaxed);
   repeat=doorbell_repeat_[slot].observe(frame,clock?clock():0,clock!=nullptr)?1:0;
   if(frame.protocol==doorbell433::Protocol::byron_sx)kind=EventKind::byron_sx_candidate;
   else if(frame.protocol==doorbell433::Protocol::doorbell32)kind=EventKind::doorbell32_candidate;
 }
 // Every received capture is still retained in the same immutable RX ring.
 record_event(radio,kind,count,repeat,outcome==UserRxOutcome::ambiguous,
              durations_us,nullptr,frequency_hz);
 // Neither official sensor detection nor user recipe matching authorizes TX,
 // pairing, HA entity creation or automatic assignment to physical devices.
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
