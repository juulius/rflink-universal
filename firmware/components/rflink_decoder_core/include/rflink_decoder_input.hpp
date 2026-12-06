#pragma once
#include "rflink_universal_rx.hpp"

namespace rflink {
// One input configuration for native codecs and user recipes. Evidence type,
// phase and RF requirements are independent of acquisition implementation.
// Radio binding is optional and is normally only a user/device configuration.
struct DecoderInputConfig {
  universal::EvidenceKind kind=universal::EvidenceKind::none;
  universal::Text phase;
  universal::Text modulation;
  uint32_t min_hz=0,max_hz=0;
  size_t min_units=0,max_units=0;
  uint8_t radio=255;
  bool accepts(const universal::RxCapture& c) const {
    const auto* hz=c.rf.frequency_hz.value();
    const auto* id=c.identity.radio_id.value();
    const auto* p=c.raw_metadata.capture_phase.value();
    const auto* mod=c.rf.modulation.value();
    return hz && id && *id<3 && (radio==255 || *id==radio) &&
      *hz>=min_hz && *hz<=max_hz && c.raw.kind()==kind &&
      c.raw.count()>=min_units && c.raw.count()<=max_units &&
      p && *p==phase && mod && *mod==modulation;
  }
};
struct NativeDecoderConfig {
  universal::Text id;
  universal::Text name;
  DecoderInputConfig input;
};
inline constexpr DecoderInputConfig pulse_input(uint32_t hz,size_t min,size_t max,uint8_t radio=255) {
  return {universal::EvidenceKind::signed_pulses_us,"filtered_pulses","ook",hz,hz,min,max,radio};
}
inline constexpr DecoderInputConfig packet_input(uint8_t radio=255) {
  return {universal::EvidenceKind::fifo_bytes,"fixed_packet","fsk2",868200000u,868400000u,63,63,radio};
}
inline constexpr NativeDecoderConfig kIthoDecoder{"itho_rft","Itho RFT",packet_input()};
inline constexpr NativeDecoderConfig kRamsesDecoder{"ramses_ii","RAMSES-II",packet_input()};
// Additional input capability of the SAME codec, not a second catalog entry.
inline constexpr DecoderInputConfig kRamsesWindowInput{
  universal::EvidenceKind::fifo_bytes,"carrier_associated_window","fsk2",
  868200000u,868400000u,16,384,255};
inline constexpr NativeDecoderConfig kAcuriteDecoder{"acurite_609txc","Acurite 609TXC",pulse_input(433920000u,80,1024)};
inline constexpr NativeDecoderConfig kFineOffsetDecoder{"fineoffset_wh2","Fine Offset WH2",pulse_input(433920000u,96,1024)};
inline constexpr NativeDecoderConfig kByronDecoder{"byron_sx","Byron SX",pulse_input(433920000u,25,26)};
inline constexpr NativeDecoderConfig kDoorbellDecoder{"doorbell32","Doorbell32",pulse_input(433920000u,65,66)};
inline constexpr NativeDecoderConfig kNativeDecoders[]={
  kIthoDecoder,kRamsesDecoder,kAcuriteDecoder,kFineOffsetDecoder,kByronDecoder,kDoorbellDecoder
};
inline constexpr DecoderInputConfig user_input_config(uint8_t radio,bool packet) {
  if(packet && radio==2)return packet_input(radio);
  if(!packet && radio<2)return pulse_input(radio==0?433420000u:433920000u,2,512,radio);
  return {};
}
} // namespace rflink
