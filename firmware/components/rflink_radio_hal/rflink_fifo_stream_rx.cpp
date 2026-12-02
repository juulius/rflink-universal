#include "rflink_fifo_stream_rx.hpp"
#include "rflink_rf_profiles.hpp"
#include "esp_timer.h"
#include "driver/gpio.h"

namespace rflink {
namespace {
constexpr auto kRadio=RadioId::rf86830;
}
uint64_t FifoStreamRx868::Io::now_us(){return static_cast<uint64_t>(esp_timer_get_time());}
bool FifoStreamRx868::Io::read_count(uint8_t& out){return bus.read_rx_fifo_status(kRadio,&out)==ESP_OK;}
bool FifoStreamRx868::Io::read_state(uint8_t& out){return bus.read_marcstate(kRadio,&out)==ESP_OK;}
bool FifoStreamRx868::Io::read_bytes(uint8_t* out,size_t n){return bus.read_rx_fifo(kRadio,out,n)==ESP_OK;}
bool FifoStreamRx868::Io::carrier_high(){
  return gpio_get_level(static_cast<gpio_num_t>(kRadioPins[2].gdo2))!=0;
}
// Periodic wakeups are generated in the ESP timer task, not in an ISR.
// The threshold GPIO output is reserved for a later measured refinement.
void FifoStreamRx868::timer_wake(void* context){
  auto* self=static_cast<FifoStreamRx868*>(context);
  xTaskNotifyGive(self->worker_);
}
void FifoStreamRx868::worker_entry(void* context){
  static_cast<FifoStreamRx868*>(context)->worker_loop();
}
void FifoStreamRx868::worker_loop(){
  for(;;){
    const uint32_t wakes=ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
    std::lock_guard<std::mutex> lock(mutex_);
    if(!timer_running_ || !pump_.stats().listening)continue;
    ++wakeups_;
    if(wakes>1)coalesced_wakeups_+=wakes-1;
    pump_.poll();
  }
}
esp_err_t FifoStreamRx868::prepare_worker_locked(){
  if(worker_ && timer_)return ESP_OK;
  esp_timer_create_args_t args{};
  args.callback=&FifoStreamRx868::timer_wake;
  args.arg=this;
  args.dispatch_method=ESP_TIMER_TASK;
  args.name="rf_fifo_wake";
  args.skip_unhandled_events=true;
  auto e=esp_timer_create(&args,&timer_);
  if(e!=ESP_OK)return e;
  if(xTaskCreate(&FifoStreamRx868::worker_entry,"rf_fifo",4096,this,6,&worker_)!=pdPASS){
    (void)esp_timer_delete(timer_);timer_=nullptr;worker_=nullptr;
    return ESP_ERR_NO_MEM;
  }
  return ESP_OK;
}
bool FifoStreamRx868::pop(FifoStreamChunk& out){
  std::lock_guard<std::mutex> lock(mutex_);
  // Reuse the consumer's existing lock acquisition instead of competing
  // with the deadline task for an additional try-lock before every batch.
  sample_rssi_locked();
  return pump_.pop(out);
}
void FifoStreamRx868::sample_rssi_locked(){
  if(!timer_running_)return;
  const auto st=pump_.stats();
  if(!st.listening)return;
  const bool carrier_before=io_.carrier_high();
  const auto begin=io_.now_us();
  // Idle telemetry is slower; preserve the 20 ms cap during carrier activity.
  if(!rssi_.due(begin,st.epoch,!carrier_before))return;
  // Position is the accepted software stream frontier, not the exact
  // on-air byte associated with the RSSI register. No extra FIFO reads.
  const auto offset=pump_.next_offset();
  uint8_t raw=0;
  const bool ok=io_.bus.try_read_rssi(kRadio,&raw)==ESP_OK;
  const bool carrier_after=io_.carrier_high();
  rssi_.record(begin,io_.now_us(),st.epoch,offset,ok,raw,carrier_before && carrier_after);
}
RssiEvidence FifoStreamRx868::capture_rssi(uint32_t epoch,uint64_t offset,size_t n)const{
  std::unique_lock<std::mutex> lock(mutex_,std::try_to_lock);
  if(!lock.owns_lock()){
    RssiEvidence e{};e.association=RssiAssociation::fifo_service_coordinate;
    e.lookup_unavailable=true;return e;
  }
  return rssi_.fifo(epoch,offset,n);
}
RssiStatus FifoStreamRx868::rssi_status()const{
  std::lock_guard<std::mutex> lock(mutex_);
  auto s=rssi_.status();const auto st=pump_.stats();
  if(!st.listening || st.epoch!=s.epoch)s.valid=false;
  return s;
}
FifoStreamStats FifoStreamRx868::stats() const{
  std::lock_guard<std::mutex> lock(mutex_);
  auto s=pump_.stats();
  s.worker_wakeups=wakeups_;s.worker_coalesced_wakeups=coalesced_wakeups_;
  return s;
}
esp_err_t FifoStreamRx868::start(const RfProfile& profile){
  std::lock_guard<std::mutex> lock(mutex_);
  if(profile.id!=RfProfileId::stream_868_rx ||
     profile.rx_transport!=RxTransport::fifo_stream ||
     !profile_compatible_with_radio(profile,kRadio) ||
     !profile_has_registers(profile))return ESP_ERR_INVALID_ARG;
  if(timer_running_ || pump_.stats().listening)return ESP_ERR_INVALID_STATE;
  if(!io_.bus.state(kRadio).present)return ESP_ERR_NOT_FOUND;
  auto e=prepare_worker_locked();
  if(e!=ESP_OK)return e;
  e=io_.bus.strobe(kRadio,0x36);
  if(e!=ESP_OK)return e;
  // Wait for IDLE before modifying the modem. No indefinite SPI loop.
  const auto deadline=io_.now_us()+100000;
  uint8_t state=0xff;
  do{
    if((e=io_.bus.read_marcstate(kRadio,&state))!=ESP_OK)return e;
    if((state&0x1f)==0x01)break;
  }while(io_.now_us()<deadline);
  if((state&0x1f)!=0x01)return ESP_ERR_TIMEOUT;
  // GDO2 is carrier sense for this profile; input only before modem output.
  const auto carrier_pin=static_cast<gpio_num_t>(kRadioPins[2].gdo2);
  if((e=gpio_set_direction(carrier_pin,GPIO_MODE_INPUT))!=ESP_OK)return e;
  const auto f=cc1101_frequency_word(profile.frequency_hz);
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
  for(size_t i=0;i<profile.register_count;++i)
    if((e=install(profile.modem_registers[i]))!=ESP_OK)return e;
  if((e=io_.bus.enter_rx_verified(kRadio))!=ESP_OK){
    (void)io_.bus.strobe(kRadio,0x36);return e;
  }
  // No timer can run before verified RX; the mutex protects startup from
  // an immediate wake. Failure leaves the pump stopped and modem IDLE.
  e=esp_timer_start_periodic(timer_,1000);
  if(e!=ESP_OK){(void)io_.bus.strobe(kRadio,0x36);return e;}
  rssi_.reset();pump_.start();timer_running_=true;return ESP_OK;
}
esp_err_t FifoStreamRx868::stop(){
  // Leave any unverified hardware tail behind; the next epoch is explicit.
  std::lock_guard<std::mutex> lock(mutex_);
  rssi_.reset();
  pump_.stop(); // Stops all future SPI reads even if a wake is pending.
  esp_err_t timer_error=ESP_OK;
  if(timer_running_){
    timer_error=esp_timer_stop(timer_);
    timer_running_=false;
  }
  const auto idle=io_.bus.strobe(kRadio,0x36);
  return timer_error!=ESP_OK?timer_error:idle;
}
}
