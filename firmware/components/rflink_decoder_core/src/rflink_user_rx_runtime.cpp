#include "rflink_user_rx_runtime.hpp"
#include <algorithm>
#include <set>
#include <utility>

namespace rflink {

bool UserRxRuntime::install(const UserLibrary& library,std::string& error) {
  error.clear();
  if(library.decoders().size()>UserLibrary::MAX_DECODERS) {
    error="User decoder library exceeds the safe limit";return false;
  }
  std::vector<Rule> proposed;
  std::set<std::string> seen;
  for(const auto& decoder:library.decoders()) {
    if(!decoder.enabled)continue;
    if(!user_vm::identifier(decoder.id) ||
       decoder.id.rfind("user_",0)!=0 ||
       !seen.insert(decoder.id).second ||
       user_input_config(decoder.radio,decoder.kind==FrameKind::PACKET).kind==universal::EvidenceKind::none ||
       (decoder.kind!=FrameKind::RAW && decoder.kind!=FrameKind::PACKET)) {
      error="Invalid active user decoder metadata";return false;
    }
    Rule next{};
    next.input=user_input_config(decoder.radio,decoder.kind==FrameKind::PACKET);
    next.protocol=decoder.id;
    if(!user_vm::compile(decoder.rx_source,user_vm::Mode::RX,next.rx,error))
      return false;
    // An enabled decoder must reproduce its labelled captures BEFORE it is
    // eligible to classify any live RF signal. No on-air TX ever runs here.
    UserDecoder checked=decoder;
    checked.rx=next.rx;
    if(!library.replay(checked,error))return false;
    proposed.push_back(std::move(next));
  }
  rules_=std::move(proposed);
  return true;
}

UserRxOutcome UserRxRuntime::evaluate(const universal::RxCapture& capture,const RFFrame& frame,DecodeResult& result) const {
  result=DecodeResult{};
  unsigned matches=0;
  DecodeResult only{};
  for(const auto& rule:rules_) {
    if(!rule.input.accepts(capture))continue;
    DecodeResult candidate;
    std::string why;
    if(!user_vm::receive(rule.rx,rule.protocol,frame,candidate,why) ||
       !candidate.valid)continue;
    if(++matches==1)only=std::move(candidate);
    if(matches>1){
      result.verdict=DecodeVerdict::ambiguous;
      result.integrity=DecodeIntegrity::recipe;
      return UserRxOutcome::ambiguous;
    }
  }
  if(matches==1) {
    // No user-program TX path or profile/pairing capability.
    only.transmit_supported=false;
    result=std::move(only);
    return UserRxOutcome::match;
  }
  return UserRxOutcome::none;
}

UserRxOutcome UserRxRuntime::match_capture(const universal::RxCapture& capture,
                                            DecodeResult& result) const {
  result=DecodeResult{};
  if(!std::any_of(rules_.begin(),rules_.end(),
      [&capture](const Rule& rule){return rule.input.accepts(capture);}))
    return UserRxOutcome::none;
  // A matched configuration establishes the bounded type, count, radio and
  // frequency before the interpreter owns any copy. Same VM/result for both.
  RFFrame frame{};
  frame.channel=static_cast<uint8_t>(*capture.identity.radio_id.value());
  frame.frequency_hz=static_cast<uint32_t>(*capture.rf.frequency_hz.value());
  if(capture.raw.kind()==universal::EvidenceKind::signed_pulses_us){
    std::vector<int32_t> samples(capture.raw.pulses(),capture.raw.pulses()+capture.raw.count());
    frame.kind=FrameKind::RAW;frame.raw=&samples;
    return evaluate(capture,frame,result);
  }
  std::vector<uint8_t> bytes(capture.raw.bytes(),capture.raw.bytes()+capture.raw.count());
  frame.kind=FrameKind::PACKET;frame.packet=&bytes;
  return evaluate(capture,frame,result);
}

} // namespace rflink
