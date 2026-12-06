#pragma once
// Read-only projection of the real native descriptors and boot library.
// No private recipe names, IDs, programs, samples, actions or RF data.
#include "rflink_decoder_input.hpp"
#include "rflink_user_library.hpp"
#include <array>
#include <string>

namespace rflink {
struct CatalogReceivers {
  bool published=false;
  bool fixed_packet=false;
  std::array<bool,3> listening{};
  std::array<uint32_t,3> frequency_hz{}; // actual configured profile frequencies
  bool streaming_fifo=false;
};
inline bool catalog_receiver_compatible(const DecoderInputConfig& input,const CatalogReceivers& rx){
  if(input.kind==universal::EvidenceKind::none)return false;
  if(input.kind==universal::EvidenceKind::fifo_bytes)
    return input.phase=="carrier_associated_window"?rx.streaming_fifo:rx.fixed_packet;
  return true;
}
inline bool catalog_receiver_listening(const DecoderInputConfig& input,const CatalogReceivers& rx){
  if(!rx.published || !catalog_receiver_compatible(input,rx))return false;
  const auto& hz=rx.frequency_hz;
  for(uint8_t i=0;i<3;++i){
    if(!rx.listening[i] || (input.radio!=255 && input.radio!=i) ||
       hz[i]<input.min_hz || hz[i]>input.max_hz)continue;
    if((i<2 && input.kind==universal::EvidenceKind::signed_pulses_us) ||
       (i==2 && input.kind==universal::EvidenceKind::fifo_bytes))return true;
  }
  return false;
}
inline std::string decoder_catalog_json(const CatalogReceivers& rx,const UserLibrary* library,
                                        uint8_t storage_state,bool installed){
  if(!rx.published)return "null";
  std::string out="{\"version\":1,\"storage_state\":"+std::to_string(storage_state)+
    ",\"custom_loaded\":"+(library?"true":"false")+",\"entries\":[";
  bool first=true;
  const auto row=[&](universal::Text id,universal::Text name,const DecoderInputConfig& input,
                     bool custom,bool configured,bool active,universal::Text integrity){
    if(!first)out+=',';
    first=false;
    // All strings here originate in fixed native descriptors or generated
    // ordinal labels, never user-supplied strings or decoded result fields.
    out+="{\"id\":\"";out+=id;out+="\",\"name\":\"";out+=name;
    out+="\",\"source\":\"";out+=custom?"custom":"built_in";
    out+="\",\"configured_enabled\":";out+=configured?"true":"false";
    out+=",\"installed\":";out+=active?"true":"false";
    out+=",\"receiver_compatible\":";out+=catalog_receiver_compatible(input,rx)?"true":"false";
    out+=",\"receiver_listening\":";out+=catalog_receiver_listening(input,rx)?"true":"false";
    out+=",\"frequency_min_hz\":"+std::to_string(input.min_hz)+
      ",\"frequency_max_hz\":"+std::to_string(input.max_hz)+
      ",\"min_units\":"+std::to_string(input.min_units)+
      ",\"max_units\":"+std::to_string(input.max_units)+",\"radio\":";
    out+=input.radio==255?"null":std::to_string(input.radio);
    out+=",\"modulation\":\"";out+=input.modulation;
    out+="\",\"phase\":\"";out+=input.phase;
    out+="\",\"evidence\":\"";
    out+=input.kind==universal::EvidenceKind::signed_pulses_us?"signed_pulses_us":
      input.kind==universal::EvidenceKind::fifo_bytes?"fifo_bytes":"unsupported";
    out+="\",\"integrity\":\"";out+=integrity;out+="\",\"rx_only\":true}";
  };
  for(const auto& d:kNativeDecoders){
    const auto integrity=d.id==kIthoDecoder.id?"structural":
      d.id==kByronDecoder.id || d.id==kDoorbellDecoder.id?"timing":"checksum";
    const auto& input=d.id==kRamsesDecoder.id && rx.streaming_fifo?kRamsesWindowInput:d.input;
    row(d.id,d.name,input,false,true,true,integrity);
  }
  if(library){
    size_t index=0;
    for(const auto& d:library->decoders()){
      if(index>=UserLibrary::MAX_DECODERS)break;
      ++index;
      const auto suffix=std::to_string(index);
      row("custom_"+suffix,"Custom decoder "+suffix,
          user_input_config(d.radio,d.kind==FrameKind::PACKET),
          true,d.enabled,d.enabled && installed,"recipe");
    }
  }
  out+="]}";return out;
}
} // namespace rflink
