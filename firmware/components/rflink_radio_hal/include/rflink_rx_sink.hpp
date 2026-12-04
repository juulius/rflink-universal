#pragma once
#include <cstddef>
#include <cstdint>
#include "rflink_radio_hal.hpp"
#include "rflink_universal_rx.hpp"
#include <new>
namespace rflink {
// Best-effort status-byte snapshot immediately after a CC1101 FIFO read.
struct RxPacketMetadata {
  bool has_quality=false;
  int16_t rssi_dbm_x2=0; // RSSI in 0.5 dBm units (signed raw RSSI minus offset).
  uint8_t lqi=0;         // CC1101 LQI[6:0]; CRC-OK bit is NOT valid if CRC disabled.
  int32_t frequency_offset_hz=0; // Signed FREQEST * 26MHz / 2^14.
};
// All callbacks run in the RX worker, never from the RMT ISR. Data is valid
// for this call only; ownership remains in the hardware layer.
class RxFrameSink {
 public:
  virtual ~RxFrameSink() = default;
  virtual void on_packet(RadioId radio, uint32_t frequency_hz,
                         const uint8_t* bytes, size_t count) = 0;
  // Optional v0.6.6 parity hook; existing sinks retain the old API.
  virtual void on_packet_with_metadata(RadioId radio,uint32_t frequency_hz,
      const uint8_t* bytes,size_t count,const RxPacketMetadata&) {
    on_packet(radio,frequency_hz,bytes,count);
  }
  // Signed microsecond periods, high positive and low negative.
  virtual void on_pulses(RadioId radio, uint32_t frequency_hz,
                         const int32_t* durations_us, size_t count) = 0;
};

// Transitional driver adapter. All legacy entry points converge on one
// RxCaptureSink; no decoding or RF ownership in the adapter. One reusable
// metadata object (<=4 KiB), no large worker-stack temporary or RAW copy.
// All methods run synchronously on the ordinary RX consumer only.
class RxCaptureAdapter : public RxFrameSink, public universal::RxCaptureSink {
 public:
  using ContextProvider=void(*)(universal::RxCapture&);
  void set_capture_context_provider(ContextProvider provider){context_=provider;}
  universal::RxCapture& begin_input(RadioId radio,uint32_t hz,
      universal::RxRawView raw,universal::Text phase,universal::Text modulation) {
    staging_.~RxCapture();
    new(&staging_) universal::RxCapture{};
    staging_.identity.radio_id.set(static_cast<uint8_t>(radio),universal::State::reported,"receiver_adapter");
    staging_.rf.frequency_hz.set(hz,universal::State::reported,"configured_receive_profile");
    staging_.rf.modulation.set(modulation,universal::State::reported,"configured_receive_profile");
    staging_.raw_metadata.capture_phase.set(phase,universal::State::reported,"receiver_adapter");
    staging_.raw=raw;
    return staging_;
  }
  void on_packet(RadioId radio,uint32_t hz,const uint8_t* bytes,size_t count) final {
    on_packet_with_metadata(radio,hz,bytes,count,RxPacketMetadata{});
  }
  void on_packet_with_metadata(RadioId radio,uint32_t hz,const uint8_t* bytes,
      size_t count,const RxPacketMetadata& q) final {
    auto& c=begin_input(radio,hz,universal::RxRawView::packed(universal::EvidenceKind::fifo_bytes,bytes,count),
        "fixed_packet","fsk2");
    if(q.has_quality){
      using universal::State;
      c.quality.rssi_last_dbm.set(q.rssi_dbm_x2/2.0,State::estimated,"cc1101_packet_status");
      c.quality.lqi.set(q.lqi,State::reported,"cc1101_packet_status");
      c.quality.frequency_offset_hz.set(q.frequency_offset_hz,State::reported,"cc1101_packet_status");
    }
    on_capture(c);
  }
  void on_pulses(RadioId radio,uint32_t hz,const int32_t* pulses,size_t count) final {
    auto& c=begin_input(radio,hz,universal::RxRawView::pulses(pulses,count),
        "filtered_pulses","ook");
    if(context_)context_(c);
    on_capture(c);
  }
 private:
  universal::RxCapture staging_{};
  ContextProvider context_=nullptr;
};
static_assert(sizeof(universal::RxCapture)<=4096,"decoder adapter metadata budget");
} // namespace rflink
