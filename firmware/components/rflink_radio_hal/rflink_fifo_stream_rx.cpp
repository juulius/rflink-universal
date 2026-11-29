#include "rflink_fifo_stream_rx.hpp"
#include "rflink_rf_profiles.hpp"
#include "esp_timer.h"

namespace rflink {
namespace {
constexpr auto kRadio=RadioId::rf86830;
// Independent candidate profile: preserve the synchronous reference modem
// settings, change only packet handling and GDO mapping. No runtime selector.
constexpr RegisterSetting kStream[]={
 {0x00,0x2e}, {0x02,0x00}, {0x03,0x03}, // GDO2 high-Z, GDO0 RX threshold (16 bytes)
 {0x04,0xab}, {0x05,0xfe}, {0x06,0xff}, {0x07,0x00}, {0x08,0x02},
 {0x0b,0x06}, {0x0c,0x00},
 {0x10,0x8a}, {0x11,0x83}, {0x12,0x00},
 {0x13,0x22}, {0x14,0xf8}, {0x15,0x50},
 {0x16,0x07}, {0x17,0x3c}, {0x18,0x14},
 {0x19,0x36}, {0x1a,0x6c}, {0x1b,0xc7}, {0x1c,0x00}, {0x1d,0xb1}
};
}
uint64_t FifoStreamRx868::Io::now_us(){return static_cast<uint64_t>(esp_timer_get_time());}
bool FifoStreamRx868::Io::read_count(uint8_t& out){return bus.read_rx_fifo_status(kRadio,&out)==ESP_OK;}
bool FifoStreamRx868::Io::read_state(uint8_t& out){return bus.read_marcstate(kRadio,&out)==ESP_OK;}
bool FifoStreamRx868::Io::read_bytes(uint8_t* out,size_t n){return bus.read_rx_fifo(kRadio,out,n)==ESP_OK;}
esp_err_t FifoStreamRx868::start(){
  if(pump_.stats().listening)return ESP_ERR_INVALID_STATE;
  if(!io_.bus.state(kRadio).present)return ESP_ERR_NOT_FOUND;
  auto e=io_.bus.strobe(kRadio,0x36);
  if(e!=ESP_OK)return e;
  // Wait for IDLE before modifying the modem. No indefinite SPI loop.
  const auto deadline=io_.now_us()+100000;
  uint8_t state=0xff;
  do{
    if((e=io_.bus.read_marcstate(kRadio,&state))!=ESP_OK)return e;
    if((state&0x1f)==0x01)break;
  }while(io_.now_us()<deadline);
  if((state&0x1f)!=0x01)return ESP_ERR_TIMEOUT;
  const auto f=cc1101_frequency_word(868299900);
  const RegisterSetting freq[]={{0x0d,uint8_t(f>>16)},{0x0e,uint8_t(f>>8)},{0x0f,uint8_t(f)}};
  auto install=[&](const RegisterSetting& r){
    auto err=io_.bus.write_register(kRadio,r.address,r.value);
    if(err!=ESP_OK)return err;
    uint8_t got=0xff;
    err=io_.bus.read_register(kRadio,r.address,&got);
    if(err!=ESP_OK)return err;
    const uint8_t mask=r.address==0x15?0xf7:0xff;
    return (got&mask)==(r.value&mask)?ESP_OK:ESP_ERR_INVALID_RESPONSE;
  };
  for(const auto& r:freq)if((e=install(r))!=ESP_OK)return e;
  for(const auto& r:kStream)if((e=install(r))!=ESP_OK)return e;
  if((e=io_.bus.enter_rx_verified(kRadio))!=ESP_OK){
    (void)io_.bus.strobe(kRadio,0x36);return e;
  }
  pump_.start();return ESP_OK;
}
esp_err_t FifoStreamRx868::stop(){
  // Leave any unverified hardware tail behind; the next epoch is explicit.
  pump_.stop();
  return io_.bus.strobe(kRadio,0x36);
}
}
