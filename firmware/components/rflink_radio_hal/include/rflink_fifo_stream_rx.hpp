#pragma once
#include "rflink_cc1101_spi.hpp"
#include "rflink_fifo_stream.hpp"

namespace rflink {
// Candidate hardware adapter. Not instantiated by the active firmware yet.
// The RadioManager must hold exclusive radio ownership before start/stop;
// the serialized RX worker is the only caller of poll/pop/stats.
class FifoStreamRx868 {
 public:
  explicit FifoStreamRx868(Cc1101SpiBus& bus):io_{bus},pump_(io_){}
  esp_err_t start();
  esp_err_t stop();
  void poll_once(){pump_.poll();}
  bool pop(FifoStreamChunk& out){return pump_.pop(out);}
  FifoStreamStats stats() const{return pump_.stats();}
 private:
  struct Io {
    Cc1101SpiBus& bus;
    uint64_t now_us();
    bool read_count(uint8_t& out);
    bool read_state(uint8_t& out);
    bool read_bytes(uint8_t* out,size_t n);
  };
  Io io_;
  FifoStreamPump<Io> pump_;
};
}
