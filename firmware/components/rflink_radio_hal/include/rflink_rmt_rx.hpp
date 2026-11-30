#pragma once
#include <cstddef>
#include <cstdint>
#include <array>
#include <mutex>
#include "esp_err.h"
#include "driver/rmt_rx.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "rflink_rf_profiles.hpp"
#include "rflink_rx_sink.hpp"

namespace rflink {
// RMT captures raw pulses, NEVER decodes protocols. No TX, no rolling-code state.
// Owner: RadioManager -> RmtPulseRx; no other component may attach to these GDO2 pins.
// Stable numeric diagnostic stages exposed through the local status API.
// 0=none, 1=queue, 2=channel, 3=GPIO pull, 4=callbacks,
// 5=enable, 6=initial receive, 7=receive rearm.
enum class RmtRxFailureStage : uint8_t { none, queue, channel, gpio_pull, callbacks, enable, arm, rearm };
struct RmtRssiObservation {
  uint16_t samples=0;
  int16_t min_dbm_x2=0,max_dbm_x2=0;
};
// Bounded receiver-local history. All writes/queries are serialized by the
// OOK operation lock; samples never cross an RX stop/start or enter an ISR.
class RmtRssiHistory {
 public:
  void reset(){next_=0;count_=0;}
  void add(uint64_t begin,uint64_t end,uint8_t raw){
    if(end<begin)return;
    const int16_t signed_raw=raw>=128?int16_t(raw)-256:int16_t(raw);
    entries_[next_]={begin,end,int16_t(signed_raw-148)};
    next_=(next_+1)%entries_.size();
    if(count_<entries_.size())++count_;
  }
  RmtRssiObservation query(uint64_t begin,uint64_t end) const {
    RmtRssiObservation out{};
    if(begin>=end)return out;
    for(size_t i=0;i<count_;++i){
      const auto& s=entries_[i];
      if(s.begin<begin || s.end>end)continue;
      if(!out.samples){out.min_dbm_x2=s.dbm_x2;out.max_dbm_x2=s.dbm_x2;}
      else{
        if(s.dbm_x2<out.min_dbm_x2)out.min_dbm_x2=s.dbm_x2;
        if(s.dbm_x2>out.max_dbm_x2)out.max_dbm_x2=s.dbm_x2;
      }
      ++out.samples;
    }
    return out;
  }
 private:
  struct Sample {uint64_t begin=0,end=0;int16_t dbm_x2=0;};
  std::array<Sample,32> entries_{};
  size_t next_=0,count_=0;
};
struct PulseStats {
  bool listening=false;
  uint32_t rssi_samples=0,rssi_missed=0;
  bool rssi_valid=false;
  int16_t rssi_dbm_x2=0;
  uint64_t rssi_sample_us=0;
  uint32_t captures=0;
  uint32_t symbols=0;
  uint32_t queue_drops=0;
  // Boot-local ISR observations, including completions dropped before the worker.
  uint32_t rmt_callback_count=0;
  uint32_t rmt_rearm_success_count=0;
  uint32_t rmt_rearm_failure_count=0;
  uint64_t rmt_last_callback_us=0;
  uint64_t rmt_rearm_last_us=0; // Callback entry to successful rmt_receive return.
  uint64_t rmt_rearm_max_us=0;
  uint64_t rmt_rearm_total_us=0; // Successful attempts only; zero count means unavailable.
  uint32_t driver_errors=0;
  int32_t last_driver_error=0;
  RmtRxFailureStage last_driver_stage=RmtRxFailureStage::none;
  uint32_t short_frames=0; // legacy aggregate: fewer than two RAW durations + saturated captures
  uint32_t full_frames=0; // RMT host buffer saturated/truncated, NOT successfully decoded RF frames
  uint32_t filtered_frames=0; // >= 2 pulses before filter, < 2 after 30us filter
  uint32_t forwarded_frames=0; // actually delivered to the native decoder
  uint32_t last_symbols=0;
  uint32_t last_raw_pulses=0; // Signed GDO2 durations copied before any software filtering.
  uint32_t last_filtered_pulses=0; // Post-30us count, excluding the synthetic 5ms idle tail; 0 if not filtered.
  uint32_t last_full_symbols=0; // Last full/incomplete capture, even after later valid RX.
  uint32_t last_forwarded_pulses=0; // Survived software filtering and sent to decoder.
  uint32_t capture_capacity_symbols=512; // Host RMT receive buffer, NOT mem_block_symbols.
  uint8_t last_capture_outcome=0; // 0=forwarded,1=short,2=full,3=filtered.
};
class RmtPulseRx {
public:
  RmtPulseRx()=default;
  ~RmtPulseRx();
  RmtPulseRx(const RmtPulseRx&)=delete;
  RmtPulseRx& operator=(const RmtPulseRx&)=delete;
  esp_err_t start(RadioId radio);
  esp_err_t stop();
  // Poll only completed, separately owned buffers; RMT is already rearmed by
  // the ISR before the worker decodes anything. Never access the active slot.
  void poll_once();
  void set_frame_sink(RxFrameSink* sink) { sink_ = sink; }
  // Optional worker-only evidence tap: exact RMT durations before the 30us
  // software filter / synthetic idle tail. Never called from the RMT ISR.
  // stage 0=complete candidate, 1=short, 2=full/incomplete.
  using CaptureObserver=void (*)(void*,RadioId,const int32_t*,size_t,uint16_t,uint8_t);
  void set_capture_observer(CaptureObserver fn,void* context){
    capture_observer_=fn;capture_context_=context;
  }
  // Worker-only, under the same OOK operation lock as poll_once.
  void note_rssi_sample(uint64_t begin,uint64_t end,bool valid,uint8_t raw);
  RmtRssiObservation capture_rssi() const {return capture_rssi_;}
  PulseStats stats() const;
  RadioId radio() const {return radio_;}
private:
  static bool IRAM_ATTR on_rx_done(rmt_channel_handle_t, const rmt_rx_done_event_data_t*, void*);
  esp_err_t IRAM_ATTR arm();
  void release_queues();
  // Non-DMA RMT hardware memory stays 96 symbols. The receive target is a
  // separate host-owned buffer: 256 was repeatedly saturated on 433.92 MHz.
  // 512 is a conservative diagnostic increase; never claim it handles
  // arbitrarily long frames or silently forward a truncated capture.
  static constexpr size_t kMaxSymbols=512;
  // One RMT-owned capture slot plus two slots for completed recordings.
  // Bounded internal RAM, independent from PSRAM log/detail buffers.
  static constexpr size_t kCaptureSlots=3;
  rmt_symbol_word_t symbols_[kCaptureSlots][kMaxSymbols]{};
  // Keep scratch off the 8 KiB FreeRTOS RX worker stack. It is owned by the
  // receiver and never accessed by the ISR or HTTP task.
  std::array<int32_t,kMaxSymbols*2> scratch_{};
  rmt_channel_handle_t channel_=nullptr;
  QueueHandle_t done_=nullptr;
  QueueHandle_t free_slots_=nullptr;
  // Accessed only at startup (after RMT disable) or in RMT on_recv_done ISR.
  uint8_t active_slot_isr_=0;
  // RMT hardware glitch filter, clamped to the actual RMT source clock.
  // The 30us RF pulse filter is applied separately after capture.
  uint32_t hardware_filter_ns_=0;
  // Precomputed in start(); ISR rearm never builds configuration on its stack.
  rmt_receive_config_t receive_config_{};
  RadioId radio_=RadioId::rf43342;
  RmtRssiHistory rssi_history_{};
  RmtRssiObservation capture_rssi_{};
  RxFrameSink* sink_ = nullptr;
  CaptureObserver capture_observer_=nullptr;
  void* capture_context_=nullptr;
  mutable std::mutex stats_mutex_;
  PulseStats stats_{};
  // The ESP32-S3 toolchain does not guarantee std::atomic<uint32_t> is
  // lock-free. Use a short SMP FreeRTOS spinlock, never the std::mutex in ISR.
  // Both the ISR writer and task reader hold this same dedicated mux.
  mutable portMUX_TYPE queue_drop_mux_=portMUX_INITIALIZER_UNLOCKED;
  uint32_t queue_drops_isr_=0;
  uint32_t callback_count_isr_=0;
  uint32_t rearm_success_count_isr_=0;
  uint32_t rearm_failure_count_isr_=0;
  uint64_t last_callback_us_isr_=0;
  uint64_t rearm_last_us_isr_=0;
  uint64_t rearm_max_us_isr_=0;
  uint64_t rearm_total_us_isr_=0;
  int32_t rearm_error_isr_=0; // recorded in ISR, consumed by RX task
};
} // namespace rflink
