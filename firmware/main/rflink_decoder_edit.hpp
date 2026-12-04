#pragma once
// Explicit edits to the existing UserLibrary, never the active RX runtime.
// The caller owns authorization, generation checks and durable NVS save.
#include "rflink_user_library.hpp"
#include "rflink_decoder_input.hpp"
#include <charconv>
#include <string_view>

namespace rflink {
inline bool parse_decoder_samples(std::string_view text,uint8_t radio,FrameKind kind,
                                  std::vector<CapturedFrame>& samples,std::string& error){
  samples.clear();
  if(text.empty() || text.size()>8192 || (kind!=FrameKind::RAW && kind!=FrameKind::PACKET) ||
     user_input_config(radio,kind==FrameKind::PACKET).kind==universal::EvidenceKind::none){
    error="Unsupported input or sample size";return false;
  }
  while(!text.empty()){
    const auto end=text.find('\n');
    auto line=text.substr(0,end);
    text=end==std::string_view::npos?std::string_view{}:text.substr(end+1);
    if(!line.empty() && line.back()=='\r')line.remove_suffix(1);
    if(line.empty())continue;
    const auto colon=line.find(':');
    if(colon==std::string_view::npos || samples.size()>=UserLibrary::MAX_SAMPLES){
      error="Use action: comma-separated values, up to 12 samples";return false;
    }
    CapturedFrame f{};
    f.channel=radio;f.kind=kind;f.label=std::string(line.substr(0,colon));
    if(!user_vm::identifier(f.label)){error="Invalid action label";return false;}
    auto values=line.substr(colon+1);
    for(;;){
      const auto comma=values.find(',');
      auto token=values.substr(0,comma);
      while(!token.empty() && token.front()==' ')token.remove_prefix(1);
      while(!token.empty() && token.back()==' ')token.remove_suffix(1);
      if(token.empty()){error="Missing sample value";return false;}
      int32_t n=0;
      const auto parsed=std::from_chars(token.data(),token.data()+token.size(),n);
      if(parsed.ec!=std::errc{} || parsed.ptr!=token.data()+token.size()){
        error="Sample values must be integers";return false;
      }
      if(kind==FrameKind::RAW){
        if(!n || n< -1000000 || n>1000000 || f.raw.size()>=512){
          error="Invalid or excessive pulse durations";return false;
        }
        f.raw.push_back(n);
      }else{
        if(n<0 || n>255 || f.packet.size()>=63){error="Invalid packet byte";return false;}
        f.packet.push_back(static_cast<uint8_t>(n));
      }
      if(comma==std::string_view::npos)break;
      values.remove_prefix(comma+1);
    }
    if(kind==FrameKind::PACKET && f.packet.size()!=63){
      error="Fixed packet examples must contain 63 bytes";return false;
    }
    samples.push_back(std::move(f));
  }
  if(samples.size()<3){error="Record at least three examples per action";return false;}
  return true;
}
inline bool edit_decoder(UserLibrary& library,std::string_view op,const std::string& id,
                         const std::string& name,uint8_t radio,FrameKind kind,
                         std::string_view text,bool fixed_packet,std::string& error){
  const auto* old=library.decoder(id);
  if(op=="enable" || op=="disable"){
    if(!old){error="Decoder not found";return false;}
    if(op=="enable" && old->kind==FrameKind::PACKET && !fixed_packet){
      error="This firmware needs packet framing before enabling packet recipes";return false;
    }
    return library.enable_decoder(id,op=="enable",error);
  }
  if(op=="remove"){
    if(!library.remove_decoder(id)){error="Disable the decoder and remove profile references first";return false;}
    return true;
  }
  if(op=="rename"){
    if(!old){error="Decoder not found";return false;}
    auto replacement=*old;replacement.name=name;
    return library.upsert_decoder(std::move(replacement),error);
  }
  if(op!="create" && op!="replace"){error="Unknown decoder operation";return false;}
  if((op=="create" && old) || (op=="replace" && (!old || old->enabled))){
    error="Use a new ID or disable the existing decoder before replacing it";return false;
  }
  if(old)for(const auto& profile:library.profiles())if(profile.protocol==id){
    error="Cannot replace rules referenced by a device profile";return false;
  }
  std::vector<CapturedFrame> samples;
  if(!parse_decoder_samples(text,radio,kind,samples,error))return false;
  UserDecoder recipe;
  if(!UserLibrary::codebook(id,name,samples,recipe,error))return false;
  // This management flow creates RX-only drafts. Never persist generated TX.
  recipe.tx_source.clear();recipe.tx={};recipe.enabled=false;
  if(!library.replay(recipe,error))return false;
  return library.upsert_decoder(std::move(recipe),error);
}
} // namespace rflink
