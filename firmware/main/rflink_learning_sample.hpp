#pragma once
// On-demand reconstruction from existing retained log evidence. No RX-side
// storage or mutation. Original capture is never edited.
#include "rflink_log_store.hpp"
#include "rflink_log_details.hpp"
#include "rflink_pulse_filter.hpp"
#include "rflink_decoder_input.hpp"
#include <string>
#include <cstring>

namespace rflink {
inline bool learning_event_eligible(const LogRecord& e){
  const auto code=static_cast<LogCode>(e.code);
  if(e.radio<2){
    return e.stream==static_cast<uint8_t>(LogStream::signal) &&
      (e.flags&kUnified433Capture) && e.correlation_id && e.count>=2 &&
      e.count<=1022 && e.profile<512 && e.rx_decoder_count>=3 &&
      e.rx_decoder_count<=512 &&
      ((code==LogCode::rmt_raw_capture && e.value==0) ||
       code==LogCode::user_rx_match || code==LogCode::acurite_609txc ||
       code==LogCode::fineoffset_wh2 || is_doorbell_candidate(code));
  }
  return e.radio==2 && e.stream<=static_cast<uint8_t>(LogStream::noise) &&
    e.correlation_id && e.count==63 &&
    (code==LogCode::unknown_packet || code==LogCode::itho ||
     code==LogCode::ramses || code==LogCode::user_rx_match);
}
// Returns a bounded decimal line suitable for the existing codebook editor.
// The caller supplies aligned scratch with at least 1024 entries. Check the
// recorded post-filter count before using a reconstructed 433 waveform.
inline bool learning_values(const LogRecord& e,const DetailSnapshot& detail,
                            int32_t* scratch,size_t capacity,std::string& values){
  values.clear();
  if(!learning_event_eligible(e) || detail.size<sizeof(RfDetailMeta))return false;
  RfDetailMeta meta{};
  std::memcpy(&meta,detail.bytes.data(),sizeof(meta));
  const auto input=user_input_config(e.radio,e.radio==2);
  if(meta.count!=e.count || meta.frequency_hz<input.min_hz ||
     meta.frequency_hz>input.max_hz || meta.uptime_ms!=e.uptime_ms)return false;
  const auto* bytes=detail.bytes.data()+sizeof(meta);
  if(e.radio<2){
    if(detail.format!=DetailFormat::pulses || !scratch || capacity<1024 ||
       detail.size!=sizeof(meta)+size_t(meta.count)*sizeof(int32_t)+sizeof(RmtRawMeta))return false;
    std::memcpy(scratch,bytes,size_t(meta.count)*sizeof(int32_t));
    for(size_t i=0;i<meta.count;++i)
      if(!scratch[i] || scratch[i]<-32767 || scratch[i]>32767)return false;
    const bool last_high=scratch[meta.count-1]>0;
    const auto filtered=filter_short_pulses_inplace(scratch,meta.count,kDecoderPulseFilterUs);
    if(filtered<2)return false;
    const auto n=append_idle_termination_inplace(scratch,filtered,capacity,kDecoderIdleTailUs,last_high);
    if(n!=e.rx_decoder_count || n>input.max_units)return false;
    for(size_t i=0;i<n;++i){
      if(!scratch[i] || scratch[i]<-1000000 || scratch[i]>1000000){values.clear();return false;}
      if(i)values+=',';
      values+=std::to_string(scratch[i]);
    }
  }else{
    if(detail.format!=DetailFormat::packet || detail.size!=sizeof(meta)+63)return false;
    for(size_t i=0;i<63;++i){
      if(i)values+=',';
      values+=std::to_string(unsigned(bytes[i]));
    }
  }
  return !values.empty();
}
} // namespace rflink
