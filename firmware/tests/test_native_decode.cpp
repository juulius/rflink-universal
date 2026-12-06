#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>
#include <array>
#include "rflink_native_decoder.hpp"
#include "rflink_433_weather_rx.hpp"
#include "rflink_itho_codec.hpp"
#include "rflink_ramses_codec.hpp"
#include "fixtures/synthetic_ramses.hpp"
static std::vector<int32_t> synthetic_pwm(const std::vector<uint8_t>& bytes,
                                          int long_us, bool invert=false) {
  std::vector<int32_t> result;
  result.reserve(bytes.size()*16);
  for(uint8_t b:bytes)for(unsigned bit=0;bit<8;++bit){
    bool one=(b&(0x80u>>bit))!=0;
    if(invert)one=!one;
    result.push_back(one?long_us:500);
    result.push_back(-1000);
  }
  return result;
}
int main(){
  using namespace rflink;
  NativeDecoder d;
  DecodeResult observed{};
  unsigned result_calls=0;
  struct Seen { DecodeResult* result;unsigned* calls; } seen{&observed,&result_calls};
  d.set_result_observer([](void* ctx,const universal::RxCapture&,const DecodeResult& r){
    auto& out=*static_cast<Seen*>(ctx);*out.result=r;++*out.calls;
  },&seen);
  const auto packet_a=synthetic_ramses::frame(0x31d9);
  d.on_packet(RadioId::rf86830,868299900,packet_a.data(),packet_a.size());
  auto a=d.snapshot();
  assert(a.ramses_messages==1 && a.last_protocol==RecognizedProtocol::ramses_ii);
  assert(a.last_ramses_command==0x31d9);
  assert(result_calls==1 && observed.valid && observed.protocol=="ramses_ii" &&
         observed.verdict==DecodeVerdict::matched && observed.integrity==DecodeIntegrity::checksum &&
         observed.identity_key.empty() && !observed.transmit_supported);
  const auto packet_b=synthetic_ramses::frame(0x22f1);
  d.on_packet(RadioId::rf86830,868299900,packet_b.data(),packet_b.size());
  a=d.snapshot();assert(a.ramses_messages==2 && a.itho_messages==0);
  auto invalid=packet_a;invalid[0]=0xff;
  d.on_packet(RadioId::rf86830,868299900,invalid.data(),invalid.size());
  a=d.snapshot();assert(a.unknown_packet_inputs==1 &&
    a.unknown_prefix_inputs==1 && a.unknown_decode_inputs==0);
  auto data=itho::build_speed_payload(0x16,{{0x11,0x22,0x33}},1,itho::SpeedCommand::LOW);
  auto packet=itho::encode_payload(data,0xAC);
  assert(packet.size()==63);
  itho::Decoded direct{};assert(itho::decode_packet(packet,direct) && direct.speed==2);
  d.on_packet(RadioId::rf86830,868299900,packet.data(),packet.size());
  a=d.snapshot();
  // Valid Itho commands can ALSO parse as RAMSES-II; legacy score gives RAMSES precedence.
  assert(a.overlapping_decodes>=1 && a.ramses_messages==3 && a.last_protocol==RecognizedProtocol::ramses_ii);
  assert(observed.overlapping && observed.protocol=="ramses_ii");
  int32_t pulses[]={350,-1050,1050,-350};
  d.on_pulses(RadioId::rf43342,433420000,pulses,4);
  d.on_pulses(RadioId::rf43392,433920000,pulses,4);
  a=d.snapshot();assert(a.pulse_inputs_43342==1 && a.pulse_inputs_43392==1);
  d.on_packet(RadioId::rf43392,433920000,packet.data(),packet.size());
  a=d.snapshot();assert(a.rejected_inputs==1 && a.ramses_messages==3);
  unsigned char bad[63]={0};
  d.on_packet(RadioId::rf86830,868299900,bad,sizeof(bad));
  a=d.snapshot();assert(a.unknown_packet_inputs==2 &&
    a.unknown_prefix_inputs==2 && a.unknown_decode_inputs==0);
  // A packet can have the supported preamble but still fail all known
  // protocol decoders. Distinguish that case from random fixed-FIFO noise.
  std::array<uint8_t,63> undecodable{};
  undecodable[0]=0x00;undecodable[1]=0xB3;undecodable[2]=0x2A;
  undecodable[3]=0xAB;undecodable[4]=0x2A;
  d.on_packet(RadioId::rf86830,868299900,undecodable.data(),undecodable.size());
  a=d.snapshot();
  assert(a.unknown_packet_inputs==3 &&
    a.unknown_prefix_inputs==2 && a.unknown_decode_inputs==1);
  // A 512-symbol RMT capture may contain up to 1024 pulse durations.
  // The decoder can receive that raw capture without falsely decoding it.
  std::array<int32_t,1024> long_capture{};
  for(size_t i=0;i<long_capture.size();++i)long_capture[i]=i%2?-350:350;
  d.on_pulses(RadioId::rf43392,433920000,long_capture.data(),long_capture.size());
  a=d.snapshot();assert(a.pulse_inputs_43392==2);
  std::array<int32_t,1025> invalid_capture{};
  d.on_pulses(RadioId::rf43392,433920000,invalid_capture.data(),invalid_capture.size());
  a=d.snapshot();assert(a.rejected_inputs==2);

  // Native v0.6.6 checksum-protected 433.92 weather decoders. These are
  // deliberately synthetic examples, not evidence of real sensor reception.
  const std::vector<uint8_t> wh2_bytes{0xff,0x45,0xa1,0x2c,0x37,0xa5};
  auto wh2=synthetic_pwm(wh2_bytes,1500);
  auto weather=weather433::decode(wh2.data(),wh2.size(),433920000);
  assert(weather.protocol==weather433::Protocol::fineoffset_wh2 &&
         weather.integrity_verified && weather.sensor_id==0x5a &&
         weather.temperature_tenths_c==300 && weather.humidity_percent==55);
  d.on_pulses(RadioId::rf43392,433920000,wh2.data(),wh2.size());
  a=d.snapshot();
  assert(a.fineoffset_wh2_messages==1 &&
         a.last_protocol==RecognizedProtocol::fineoffset_wh2);
  assert(observed.valid && observed.protocol=="fineoffset_wh2" && observed.integrity==DecodeIntegrity::checksum);
  assert(observed.identity_key=="90" && observed.fields.size()==2 && observed.fields[0].value=="300");
  RxRecentEvent events[32]{};
  size_t used=d.recent_events(events,32);
  assert(used>0 && events[used-1].kind==EventKind::fineoffset_wh2);
  // Wrong 433.42 band is not silently treated as WH2.
  d.on_pulses(RadioId::rf43342,433420000,wh2.data(),wh2.size());
  assert(d.snapshot().fineoffset_wh2_messages==1);
  // A single valid-timing payload bit flip MUST fail the CRC.
  auto bad_wh2=wh2;
  bad_wh2[2*25]=bad_wh2[2*25]==500?1500:500;
  assert(weather433::decode(bad_wh2.data(),bad_wh2.size(),433920000).protocol==
         weather433::Protocol::none);
  d.on_pulses(RadioId::rf43392,433920000,bad_wh2.data(),bad_wh2.size());
  assert(d.snapshot().fineoffset_wh2_messages==1);
  assert(weather433::decode(wh2.data(),wh2.size()-1,433920000).protocol==
         weather433::Protocol::none);
  // v0.6.6 Acurite 609TXC: 40-bit packet, additive checksum, plausible
  // temperature/humidity, battery low bit.
  const std::vector<uint8_t> ac_bytes{0x3a,0x81,0x2c,0x41,0x28};
  auto ac=synthetic_pwm(ac_bytes,1000);
  auto direct_ac=weather433::decode(ac.data(),ac.size(),433920000);
  assert(direct_ac.protocol==weather433::Protocol::acurite_609txc &&
         direct_ac.integrity_verified && direct_ac.sensor_id==0x3a &&
         direct_ac.temperature_tenths_c==300 && direct_ac.humidity_percent==65 &&
         direct_ac.battery_low);
  d.on_pulses(RadioId::rf43392,433920000,ac.data(),ac.size());
  assert(d.snapshot().acurite_609txc_messages==1 &&
         d.snapshot().last_protocol==RecognizedProtocol::acurite_609txc);
  used=d.recent_events(events,32);
  assert(used>0 && events[used-1].kind==EventKind::acurite_609txc);
  auto bad_ac=ac;
  bad_ac[2*24]=bad_ac[2*24]==500?1000:500;
  assert(weather433::decode(bad_ac.data(),bad_ac.size(),433920000).protocol==
         weather433::Protocol::none);
  d.on_pulses(RadioId::rf43392,433920000,bad_ac.data(),bad_ac.size());
  assert(d.snapshot().acurite_609txc_messages==1);
  // Both codecs tolerate an unrelated leading mark/gap before the packet.
  auto leading_noise=ac;
  leading_noise.insert(leading_noise.begin(),{-250,125});
  assert(weather433::decode(leading_noise.data(),leading_noise.size(),433920000).protocol==
         weather433::Protocol::acurite_609txc);
  // Inverted marker mapping is supported only if the full integrity check
  // and timing contract still hold; an inverted on-air waveform is not TX.
  const auto inverted=synthetic_pwm(wh2_bytes,1500,true);
  assert(weather433::decode(inverted.data(),inverted.size(),433920000).protocol==
         weather433::Protocol::fineoffset_wh2);
  // Unrelated RMT captures and invalid channel inputs never create devices.
  std::vector<int32_t> noise(512);
  for(size_t i=0;i<noise.size();++i)noise[i]=i%2?-450:450;
  assert(weather433::decode(noise.data(),noise.size(),433920000).protocol==
         weather433::Protocol::none);
  assert(weather433::decode(noise.data(),noise.size(),868299900).protocol==
         weather433::Protocol::none);
  // Synthetic, unrelated-to-user fixed values: independent protocol fixtures.
  std::vector<int32_t> byron{333};
  for(int b=11;b>=0;--b){const bool one=(0xA52u>>b)&1u;byron.push_back(one?-666:-333);byron.push_back(one?333:666);}
  byron.push_back(-5000);
  const auto bx=doorbell433::decode(byron.data(),byron.size(),433920000);
  assert(bx.protocol==doorbell433::Protocol::byron_sx && bx.bits==0xA52u);
  std::vector<int32_t> bell;
  for(int b=31;b>=0;--b){const bool one=(0x12345678u>>b)&1u;bell.push_back(one?1425:425);bell.push_back(one?-600:-1600);}
  bell.push_back(425);
  const auto dx=doorbell433::decode(bell.data(),bell.size(),433920000);
  assert(dx.protocol==doorbell433::Protocol::doorbell32 && dx.bits==0x12345678u);
  bell.push_back(-5000);
  assert(doorbell433::decode(bell.data(),bell.size(),433920000).bits==dx.bits);
  assert(doorbell433::decode(bell.data(),bell.size(),433420000).protocol==doorbell433::Protocol::none);
  assert(doorbell433::decode(bell.data(),bell.size()-2,433920000).protocol==doorbell433::Protocol::none);
  auto bad_bell=bell;bad_bell[2]=10;
  assert(doorbell433::decode(bad_bell.data(),bad_bell.size(),433920000).protocol==doorbell433::Protocol::none);
  doorbell433::RepeatObservation repeats;
  assert(!repeats.observe(dx,100,true));
  assert(repeats.observe(dx,170,true));
  assert(!repeats.observe(dx,500,true));
  assert(!repeats.observe(bx,570,true));
  assert(!repeats.observe(bx,580,false));
  assert(!repeats.observe(bx,590,true));
  d.on_pulses(RadioId::rf43392,433920000,bell.data(),bell.size());
  used=d.recent_events(events,32);
  assert(events[used-1].kind==EventKind::doorbell32_candidate && events[used-1].command==0);
  assert(!observed.valid && observed.verdict==DecodeVerdict::candidate && observed.integrity==DecodeIntegrity::timing &&
         observed.protocol=="doorbell32" && observed.identity_key.empty() && observed.action.empty());
  d.on_pulses(RadioId::rf43392,433920000,byron.data(),byron.size());
  used=d.recent_events(events,32);
  assert(events[used-1].kind==EventKind::byron_sx_candidate);
  assert(observed.verdict==DecodeVerdict::candidate && observed.protocol=="byron_sx");
  // A bounded window can contain multiple arbitrarily aligned, checksum-
  // protected frames. They are NOT fixed packets and retain RAW only once.
  using namespace rflink::universal;
  std::array<uint8_t,384> stream{};
  auto embed=[&](const std::array<uint8_t,63>& src,size_t offset){
    for(size_t i=0;i<src.size()*8;++i)
      if(src[i/8]&(0x80u>>(i%8)))stream[(offset+i)/8]|=0x80u>>((offset+i)%8);
  };
  embed(packet_a,641);embed(packet_b,2103);
  auto& window=d.begin_input(RadioId::rf86830,868299900u,
      RxRawView::packed(EvidenceKind::fifo_bytes,stream.data(),stream.size()),
      "carrier_associated_window","fsk2");
  const auto before=d.snapshot();
  const auto calls_before=result_calls;
  d.on_capture(window);
  const auto after=d.snapshot();
  assert(observed.verdict==DecodeVerdict::matched && observed.valid && observed.protocol=="ramses_ii");
  assert(after.capture_inputs==before.capture_inputs+1);
  assert(after.stream_inputs==before.stream_inputs+1 &&
         after.unsupported_inputs==before.unsupported_inputs);
  assert(after.ramses_messages==before.ramses_messages+2 &&
         after.packet_inputs==before.packet_inputs && result_calls==calls_before+2);
  assert(after.last_ramses_command==0x22f1 && !kIthoDecoder.input.accepts(window));
  assert(kRamsesWindowInput.accepts(window));
  // Repeated coordinates in one epoch cannot count the same telegrams twice.
  window.identity.rx_epoch.set(12,State::reported,"test");
  window.raw_metadata.source_offset.set(4000,State::reported,"test");
  window.raw_metadata.source_offset_unit.set("bytes",State::reported,"test");
  d.on_capture(window);
  assert(d.snapshot().ramses_messages==after.ramses_messages+2);
  d.on_capture(window);
  assert(d.snapshot().ramses_messages==after.ramses_messages+2);
  assert(observed.verdict==DecodeVerdict::none);
  window.identity.rx_epoch.set(13,State::reported,"test");
  d.on_capture(window);
  assert(d.snapshot().ramses_messages==after.ramses_messages+4);
  // A zeroed window and a frame with no valid terminator cannot emit matches.
  std::array<uint8_t,384> empty{};
  auto& noise_window=d.begin_input(RadioId::rf86830,868299900u,
      RxRawView::packed(EvidenceKind::fifo_bytes,empty.data(),empty.size()),
      "carrier_associated_window","fsk2");
  d.on_capture(noise_window);
  assert(observed.verdict==DecodeVerdict::none && d.snapshot().ramses_messages==after.ramses_messages+4);
  // Wrong band: no compatibility and no recognition.
  auto& wrong_window=d.begin_input(RadioId::rf43392,433920000u,
      RxRawView::packed(EvidenceKind::fifo_bytes,stream.data(),stream.size()),
      "carrier_associated_window","fsk2");
  d.on_capture(wrong_window);
  assert(observed.verdict==DecodeVerdict::unsupported && d.snapshot().ramses_messages==after.ramses_messages+4);
  auto& pulse_capture=d.begin_input(RadioId::rf43392,433920000u,
      RxRawView::pulses(pulses,4),"filtered_pulses","ook");
  assert(!kIthoDecoder.input.accepts(pulse_capture));
  d.on_capture(pulse_capture);
  assert(d.snapshot().pulse_inputs_43392==after.pulse_inputs_43392+1);
  // Native capability follows RF evidence rather than the physical slot.
  auto& other_slot=d.begin_input(RadioId::rf43342,433920000u,
      RxRawView::pulses(bell.data(),bell.size()),"filtered_pulses","ook");
  d.on_capture(other_slot);
  used=d.recent_events(events,32);
  assert(events[used-1].kind==EventKind::doorbell32_candidate);
  assert(result_calls==d.snapshot().capture_inputs+3); // three two-telegram stream inputs
  // Both user recipe types must traverse the same NativeDecoder result
  // observer and existing redacted event projection as built-in codecs.
  NativeDecoder custom;
  UserLibrary library;
  std::string error;
  std::vector<CapturedFrame> raw_samples,packet_samples;
  for(int32_t delta:{-5,0,5}){
    CapturedFrame sample{};
    sample.channel=1;sample.kind=FrameKind::RAW;sample.label="on";
    sample.raw={500+delta,-450,500+delta,-450,500+delta,-450,500+delta,-450};
    raw_samples.push_back(sample);
    CapturedFrame p{};
    p.channel=2;p.kind=FrameKind::PACKET;p.label="pressed";p.packet.resize(63,0x6a);
    packet_samples.push_back(p);
  }
  UserDecoder raw_recipe,packet_recipe;
  assert(UserLibrary::codebook("user_raw","RAW fixture",raw_samples,raw_recipe,error));
  assert(UserLibrary::codebook("user_packet","Packet fixture",packet_samples,packet_recipe,error));
  assert(library.upsert_decoder(raw_recipe,error) && library.upsert_decoder(packet_recipe,error));
  assert(library.enable_decoder("user_raw",true,error) && library.enable_decoder("user_packet",true,error));
  assert(custom.install_user_library(library,error));
  DecodeResult custom_seen{};
  unsigned custom_calls=0;
  Seen custom_ctx{&custom_seen,&custom_calls};
  custom.set_result_observer([](void* ctx,const RxCapture&,const DecodeResult& r){
    auto& out=*static_cast<Seen*>(ctx);*out.result=r;++*out.calls;
  },&custom_ctx);
  custom.on_pulses(RadioId::rf43392,433920000u,raw_samples[1].raw.data(),raw_samples[1].raw.size());
  assert(custom_calls==1 && custom_seen.valid && custom_seen.protocol=="user_raw" &&
         custom_seen.verdict==DecodeVerdict::matched && custom_seen.integrity==DecodeIntegrity::recipe &&
         custom_seen.action=="on" && !custom_seen.transmit_supported);
  custom.on_packet(RadioId::rf86830,868299900u,packet_samples[1].packet.data(),packet_samples[1].packet.size());
  assert(custom_calls==2 && custom_seen.valid && custom_seen.protocol=="user_packet" &&
         custom_seen.verdict==DecodeVerdict::matched && custom_seen.integrity==DecodeIntegrity::recipe &&
         custom_seen.action=="pressed" && !custom_seen.transmit_supported);
  assert(custom.snapshot().user_rx_matches==2);
  used=custom.recent_events(events,32);
  assert(used==2 && events[0].kind==EventKind::user_match && events[1].kind==EventKind::user_match);
  // A deliberately damaged Itho checksum is not a checksum-verified match.
  // Search a bounded set of synthetic checksum variants that the existing
  // structural Itho decoder accepts but RAMSES checksum validation rejects.
  bool structural=false;
  for(unsigned change=1;change<256 && !structural;++change){
    auto corrupt=data;corrupt.back()^=static_cast<uint8_t>(change);
    const auto encoded=itho::encode_payload(corrupt,0xAC);
    rflink_ramses_ii::Frame r{};
    itho::Decoded i{};
    if(rflink_ramses_ii::decodePacked(encoded.data(),encoded.size(),r) ||
       !itho::decode_packet(encoded,i) || !i.valid)continue;
    d.on_packet(RadioId::rf86830,868299900u,encoded.data(),encoded.size());
    assert(observed.valid && observed.protocol=="itho_rft" &&
           observed.integrity==DecodeIntegrity::structural &&
           observed.action=="speed" && !observed.transmit_supported);
    structural=true;
  }
  assert(structural);
  puts("PASS native RX decoder: Itho/RAMSES, checksum-protected WH2/Acurite receive-only, rejection paths");
}
