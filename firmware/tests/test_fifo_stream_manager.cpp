#include "rflink_radio_manager.hpp"
#include <cassert>
using namespace rflink;
struct Mock final:RadioTransport {
  bool offer=false,fail_start=false,fail_stop=false;
  unsigned starts=0,stops=0,legacy=0,txs=0,pulses=0;
  bool start_packet_rx(RadioId,const RfProfile&) override{++legacy;return true;}
  bool stop_packet_rx(RadioId) override{++legacy;return true;}
  bool start_pulse_rx(RadioId,const RfProfile&) override{++pulses;return true;}
  bool stop_pulse_rx(RadioId) override{--pulses;return true;}
  bool supports_stream_rx(RadioId id,const RfProfile& p) const override{
    return offer && id==RadioId::rf86830 && p.id==RfProfileId::stream_868_rx;
  }
  bool start_stream_rx(RadioId id,const RfProfile& p) override{
    assert(supports_stream_rx(id,p));++starts;return !fail_start;
  }
  bool stop_stream_rx(RadioId id) override{
    assert(id==RadioId::rf86830);++stops;return !fail_stop;
  }
  PhysicalTxResult transmit_uart(RadioId,const RfProfile&,const EncodedTxFrame&) override{
    ++txs;return {true,true,TxFailureStage::none};
  }
};
int main(){
  const auto& p=rf_profile(RfProfileId::stream_868_rx);
  assert(p.rx_transport==RxTransport::fifo_stream && profile_has_registers(p));
  assert(!uart_tx_preset_valid(p) && !packet_tx_preset_valid(p));
  Mock io;RadioManager m(io);
  m.set_presence(RadioId::rf86830,true,true);
  m.set_presence(RadioId::rf43392,true,true);
  assert(m.start_receive(RadioId::rf43392,RfProfileId::ook_43392_pulses)==ManagerError::none);
  assert(m.start_receive(RadioId::rf86830,p.id)==ManagerError::unsupported_transport);
  io.offer=true;
  assert(m.start_receive(RadioId::rf86830,p.id)==ManagerError::none);
  assert(m.start_receive(RadioId::rf86830,RfProfileId::itho_868_packet)==ManagerError::busy);
  uint8_t bytes[]={1,2,3,4};
  EncodedTxFrame frame{};frame.wire=bytes;frame.length=sizeof(bytes);
  assert(m.transmit_encoded(RadioId::rf86830,RfProfileId::ramses_868_packet,frame)==ManagerError::none);
  assert(io.starts==2 && io.stops==1 && io.txs==1 && io.legacy==0);
  assert(m.status(RadioId::rf86830).profile==p.id);
  io.fail_start=true;
  assert(m.transmit_encoded(RadioId::rf86830,RfProfileId::ramses_868_packet,frame)==ManagerError::restore_failure);
  assert(m.status(RadioId::rf86830).operation==RadioOperation::fault);
  assert(io.legacy==0 && io.pulses==1);
  io.fail_start=false;m.set_presence(RadioId::rf86830,true,true);
  assert(m.start_receive(RadioId::rf86830,p.id)==ManagerError::none);
  io.fail_stop=true;
  assert(m.mark_hardware_lost(RadioId::rf86830));
  assert(!m.status(RadioId::rf86830).online() && io.legacy==0);
  assert(m.status(RadioId::rf43392).operation==RadioOperation::receiving);
}
