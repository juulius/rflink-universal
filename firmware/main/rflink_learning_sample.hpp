#pragma once
#include "rflink_log_store.hpp"
#include "rflink_log_details.hpp"
#include "rflink_pulse_filter.hpp"
#include <vector>
#include <string>
#include <cstring>

namespace rflink {
// One retained event, one original evidence record. Never use stream
// windows, incomplete captures, sampled noise or uncorrelated details.
inline bool learning_event_eligible(const LogRecord& e){
  if(e.stream!=static_cast<uint8_t>(LogStream::signal) || e.radio>=3 ||
     !e.sequence || !e.correlation_id)return false;
  const auto code=static_cast<LogCode>(e.code);
  if(e.radio<2)return (e.flags&kUnified433Capture) && e.count>=6 &&
    e.count<=1022 && e.rx_decoder_count>=6 && e.rx_decoder_count<=512 &&
    (code==LogCode::rmt_raw_capture || code==LogCode::user_rx_match ||
     code==LogCode::user_rx_ambiguous || code==LogCode::acurite_609txc ||
     code==LogCode::fineoffset_wh2 || is_doorbell_candidate(code));
  return !(e.flags&kUnified433Capture) && e.count==63 &&
    (code==LogCode::unknown_packet || code==LogCode::itho || code==LogCode::ramses ||
     code==LogCode::user_rx_match || code==LogCode::user_rx_ambiguous);
}
inline bool learning_sample_values(const LogRecord& e,const DetailSnapshot& detail,
                                  std::vector<int32_t>& values){
  values.clear();
  if(!learning_event_eligible(e) || detail.size<sizeof(RfDetailMeta))return false;
  RfDetailMeta meta{};
  std::memcpy(&meta,detail.bytes.data(),sizeof(meta));
  if(meta.count!=e.count || !meta.frequency_hz)return false;
  const auto* data=detail.bytes.data()+sizeof(meta);
  if(e.radio<2){
    if(detail.format!=DetailFormat::pulses ||
       detail.size!=sizeof(meta)+size_t(meta.count)*sizeof(int32_t)+sizeof(RmtRawMeta) ||
       meta.frequency_hz!=(e.radio==0?433420000u:433920000u))return false;
    values.resize(size_t(meta.count)+1);
    std::memcpy(values.data(),data,size_t(meta.count)*sizeof(int32_t));
    for(size_t i=0;i<meta.count;++i)
      if(!values[i] || values[i]<-32767 || values[i]>32767)return false;
    const bool last_high=values[meta.count-1]>0;
    const auto filtered=filter_short_pulses_inplace(values.data(),meta.count,kDecoderMinPulseUs);
    if(filtered<2)return false;
    const auto count=append_idle_termination_inplace(values.data(),filtered,values.size(),
                                                    kDecoderIdleUs,last_high);
    if(count!=e.rx_decoder_count)return false;
    values.resize(count);
  }else{
    if(detail.format!=DetailFormat::packet || detail.size!=sizeof(meta)+63 ||
       meta.frequency_hz<868200000u || meta.frequency_hz>868400000u)return false;
    values.assign(data,data+63);
  }
  return true;
}
} // namespace rflink
