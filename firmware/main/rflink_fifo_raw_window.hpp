#pragma once
#include "rflink_fifo_stream.hpp"
#include "rflink_rx_rssi.hpp"
namespace rflink {
struct FifoRawWindow {
  std::array<uint8_t,384> bytes{};
  size_t size=0;
  uint64_t offset=0,trigger_offset=0;
  uint32_t epoch=0;
  bool incomplete=false;
  RssiEvidence rssi{};
};
// Single ordinary RX worker. No allocation, no protocol assumptions.
// Trigger is a sample near FIFO service, not an RF packet boundary.
class FifoRawCollector {
 public:
  template<class Emit> void reset(Emit emit){
    if(active_){window_.incomplete=true;emit(window_);}
    active_=false;have_=false;prior_high_=false;history_size_=0;history_write_=0;
  }
  template<class Emit> void consume(const FifoStreamChunk& c,Emit emit){
    if(!c.size || c.size>c.bytes.size())return;
    if(have_ && (epoch_!=c.epoch || next_!=c.offset))reset(emit);
    epoch_=c.epoch;have_=true;next_=c.offset+c.size;
    if(c.carrier_sample && !prior_high_ && !active_){
      window_={};window_.epoch=c.epoch;
      window_.offset=c.offset-history_size_;window_.trigger_offset=c.offset;
      for(size_t i=0;i<history_size_;++i)
        window_.bytes[window_.size++]=history_[(history_write_+history_.size()-history_size_+i)%history_.size()];
      active_=true;
    }
    prior_high_=c.carrier_sample;
    for(size_t i=0;i<c.size;++i){
      if(active_){
        window_.bytes[window_.size++]=c.bytes[i];
        if(window_.size==window_.bytes.size()){emit(window_);active_=false;}
      }
      history_[history_write_]=c.bytes[i];
      history_write_=(history_write_+1)%history_.size();
      if(history_size_<history_.size())++history_size_;
    }
  }
 private:
  FifoRawWindow window_{};
  std::array<uint8_t,64> history_{};
  size_t history_size_=0,history_write_=0;
  uint64_t next_=0;
  uint32_t epoch_=0;
  bool have_=false,prior_high_=false,active_=false;
};
}
