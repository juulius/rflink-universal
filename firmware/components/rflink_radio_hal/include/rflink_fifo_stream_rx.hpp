#pragma once
#include "rflink_cc1101_spi.hpp"
#include "rflink_fifo_stream.hpp"
#include "rflink_rx_rssi.hpp"
#include "rflink_rf_profiles.hpp"
#include "esp_timer.h"
#include "freertos/task.h"
#include <mutex>

namespace rflink {
// Boot-lifetime candidate adapter; not instantiated by active firmware yet.
// The manager holds exclusive radio ownership for start/stop. The dedicated
// task performs SPI only while the pump is listening. A single mutex
// serializes that task with lifecycle operations and short pop/snapshot calls.
// No consumer callback, decoder, HTTP or log work runs on the FIFO task.
// Construct in static storage only: the worker/timer persist across stops.
class FifoStreamRx868 {
 public:
  explicit FifoStreamRx868(Cc1101SpiBus& bus):io_{bus},pump_(io_){}
  FifoStreamRx868(const FifoStreamRx868&)=delete;
  FifoStreamRx868& operator=(const FifoStreamRx868&)=delete;
  esp_err_t start(const RfProfile& profile);
  esp_err_t stop();
  bool pop(FifoStreamChunk& out);
  FifoStreamStats stats() const;
  RssiEvidence capture_rssi(uint32_t epoch,uint64_t offset,size_t n)const;
  RssiStatus rssi_status()const;
 private:
  struct Io {
    Cc1101SpiBus& bus;
    uint64_t now_us();
    bool read_count(uint8_t& out);
    bool read_state(uint8_t& out);
    bool read_bytes(uint8_t* out,size_t n);
    bool carrier_high();
  };
  esp_err_t prepare_worker_locked();
  static void timer_wake(void* context);
  static void worker_entry(void* context);
  void worker_loop();
  void sample_rssi_locked(); // ordinary consumer pop, existing lifecycle lock
  mutable std::mutex mutex_;
  TaskHandle_t worker_=nullptr;
  esp_timer_handle_t timer_=nullptr;
  bool timer_running_=false;
  uint64_t wakeups_=0,coalesced_wakeups_=0;
  Io io_;
  FifoStreamPump<Io> pump_;
  RssiHistory rssi_{};
};
}
