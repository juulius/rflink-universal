#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <algorithm>

namespace rflink {
// One measurement/association representation for every active CC1101 RX adapter.
// RSSI is nominal register conversion, not calibrated field strength or SNR.
enum class RssiAssociation:uint8_t {none,rmt_estimated_interval,fifo_service_coordinate};
struct RssiEvidence {
  uint64_t first_us=0,last_us=0;
  int32_t sum_x2=0;
  int16_t min_x2=0,max_x2=0,last_x2=0;
  uint16_t count=0,missed=0;
  RssiAssociation association=RssiAssociation::none;
  bool lookup_unavailable=false;
};
struct RssiStatus {
  uint64_t samples=0,missed=0,last_us=0,max_read_us=0;
  uint64_t eligible_samples=0,eligible_missed=0; // adapter prequalification, not capture association
  int16_t last_x2=0;
  uint32_t epoch=0;
  bool valid=false;
};
inline int16_t nominal_rssi_x2(uint8_t raw){
  return static_cast<int16_t>((raw<128?int(raw):int(raw)-256)-148);
}
class RssiHistory {
  struct Sample {
    uint64_t begin,end,coordinate;
    uint32_t epoch;
    int16_t x2;
    bool valid,eligible;
  };
  std::array<Sample,16> ring_{};
  size_t next_=0,used_=0;
  uint64_t last_attempt_=0;
  uint32_t epoch_=0;
  bool have_epoch_=false;
  RssiStatus status_{};
 public:
  static constexpr uint64_t kIntervalUs=20000;
  static constexpr uint64_t kIdleIntervalUs=200000;
  void reset(){
    next_=used_=0;last_attempt_=0;have_epoch_=false;status_.valid=false;
  }
  bool due(uint64_t now,uint32_t epoch,bool idle=false){
    if(!have_epoch_ || epoch!=epoch_){
      reset();epoch_=epoch;status_.epoch=epoch;have_epoch_=true;last_attempt_=now;
      return false; // allow RX/AGC settling after a known boundary
    }
    const auto interval=idle?kIdleIntervalUs:kIntervalUs;
    if(now<last_attempt_ || now-last_attempt_<interval)return false;
    last_attempt_=now;return true;
  }
  void record(uint64_t begin,uint64_t end,uint32_t epoch,uint64_t coordinate,
              bool valid,uint8_t raw,bool eligible=true){
    if(end<begin || !have_epoch_ || epoch!=epoch_)return;
    status_.max_read_us=std::max(status_.max_read_us,end-begin);
    if(valid){
      ++status_.samples;status_.last_us=end;status_.last_x2=nominal_rssi_x2(raw);status_.valid=true;
    }else ++status_.missed;
    if(eligible){if(valid)++status_.eligible_samples;else ++status_.eligible_missed;}
    ring_[next_]={begin,end,coordinate,epoch,nominal_rssi_x2(raw),valid,eligible};
    next_=(next_+1)%ring_.size();if(used_<ring_.size())++used_;
  }
  RssiStatus status()const{return status_;}
  template<class Predicate> RssiEvidence collect(uint32_t epoch,RssiAssociation association,Predicate match)const{
    RssiEvidence out{};out.association=association;
    for(size_t i=0;i<used_;++i){
      const auto& s=ring_[(next_+ring_.size()-used_+i)%ring_.size()];
      if(s.epoch!=epoch || !match(s))continue;
      if(!s.valid){++out.missed;continue;}
      if(!out.count){out.first_us=s.begin;out.min_x2=out.max_x2=s.x2;}
      else {out.min_x2=std::min(out.min_x2,s.x2);out.max_x2=std::max(out.max_x2,s.x2);}
      ++out.count;out.last_us=s.end;out.last_x2=s.x2;out.sum_x2+=s.x2;
    }
    return out;
  }
  RssiEvidence pulses(uint32_t epoch,uint64_t completion,const int32_t* p,size_t n,bool complete)const{
    // Conservative estimated interval: intersect the alternatives that the
    // raw duration sum includes/excludes the 5 ms idle termination. Callback
    // latency is not measured. Short/truncated captures may have no sample.
    RssiEvidence empty{};empty.association=RssiAssociation::rmt_estimated_interval;
    if(!complete || !p || !n || n>1024)return empty;
    uint64_t duration=0;
    for(size_t i=0;i<n;++i)duration+=p[i]<0?uint64_t(-int64_t(p[i])):uint64_t(p[i]);
    if(duration<=5000 || completion<duration)return empty;
    return collect(epoch,empty.association,[&](const Sample& s){
      return s.begin>=completion-duration && s.end<=completion-5000;
    });
  }
  RssiEvidence fifo(uint32_t epoch,uint64_t offset,size_t n)const{
    return collect(epoch,RssiAssociation::fifo_service_coordinate,[&](const Sample& s){
      return s.eligible && s.coordinate>=offset && s.coordinate-offset<n;
    });
  }
};
} // namespace rflink
