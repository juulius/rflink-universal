"""Verify the live FIFO compatibility bridge preserves existing retained evidence."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CPP = r'''
#include "rflink_universal_rx_bridge.hpp"
#include <cassert>
#include <cstring>
#include <memory>
#include <cstdio>
using namespace rflink;
using namespace rflink::universal;

class Inspect final: public RxCaptureSink {
 public:
  bool called=false;
  void on_capture(const RxCapture& c) override {
    called=true;
    assert(*c.identity.capture_id.value()=="retained-v1:7:2:42");
    assert(*c.identity.event_sequence.value()==42);
    assert(*c.identity.rx_epoch.value()==3);
    assert(*c.rf.frequency_hz.value()==868299900);
    assert(*c.time.observed_at_us.value()==123456);
    assert(!c.time.duration_us.value() && !c.time.start_us.value());
    assert(!c.quality.rssi_last_dbm.value());
    assert(!c.integrity.frame_state.value());
    assert(*c.raw_metadata.bit_count.value()==32);
    assert(*c.raw_metadata.source_offset.value()==100);
    assert(*c.raw_metadata.trigger_offset.value()==102);
    assert(*c.integrity.capture_state.value()=="incomplete");
  }
};

int main() {
  auto workspace=std::make_unique<RetainedCaptureWorkspace>();
  auto store=std::make_unique<DetailStore>();
  assert(store->configure(2));
  FifoRawWindow w{};
  w.size=4;w.bytes[0]=0;w.bytes[1]=0xab;w.bytes[2]=0xff;w.bytes[3]=0x55;
  w.epoch=3;w.offset=100;w.trigger_offset=102;w.incomplete=true;
  const uint64_t key=(uint64_t(3)<<62)|42;
  {
    RetainedCaptureWorkspace::FifoLease lease(*workspace);
    Inspect inspect;
    assert(dispatch_retained_fifo(lease.stage(),7,42,123456,w,inspect)==CaptureCheck::ok);
    assert(inspect.called);
    LegacyFifoDetailSink sink(*store,key,123);
    assert(dispatch_retained_fifo(lease.stage(),7,42,123456,w,sink)==CaptureCheck::ok);
    assert(sink.saved);
    assert(store->stats().entries[6]==1);
    auto snapshot=std::make_unique<DetailSnapshot>();
    assert(store->copy(6,2,key,snapshot.get()));
    assert(snapshot->format==DetailFormat::fifo_stream);
    assert(snapshot->size==sizeof(RfDetailMeta)+w.size+sizeof(FifoRawMeta));
    RfDetailMeta meta{};
    FifoRawMeta offset{};
    std::memcpy(&meta,snapshot->bytes.data(),sizeof(meta));
    std::memcpy(&offset,snapshot->bytes.data()+sizeof(meta)+w.size,sizeof(offset));
    assert(meta.frequency_hz==868300000 && meta.uptime_ms==123 && meta.count==4);
    assert(!meta.has_quality);
    assert(std::memcmp(snapshot->bytes.data()+sizeof(meta),w.bytes.data(),w.size)==0);
    assert(offset.epoch==3 && offset.offset==100 && offset.trigger_offset==102 && offset.incomplete==1);
    assert(offset.observed_us==123456 && offset.configured_frequency_hz==868299900);
    char identity[64];
    const auto length=retained_identity(identity,sizeof(identity),7,2,42);
    assert(length && std::string_view(identity,length)=="retained-v1:7:2:42");
    assert(!retained_identity(identity,sizeof(identity),0,2,42));
    assert(!retained_identity(identity,2,7,2,42));
    const auto old_hash=meta.hash;
    assert(store->save_fifo_stream(key+1,123,w.bytes.data(),w.size,offset));
    assert(store->copy(6,2,key+1,snapshot.get()));
    std::memcpy(&meta,snapshot->bytes.data(),sizeof(meta));
    assert(meta.hash==old_hash);
    LegacyFifoDetailSink reject(*store,key+2,123);
    assert(dispatch_retained_fifo(lease.stage(),0,44,123456,w,reject)==CaptureCheck::missing_identity);
    assert(!reject.saved && store->stats().entries[6]==2);
    w.trigger_offset=104;
    assert(dispatch_retained_fifo(lease.stage(),7,44,123456,w,reject)==CaptureCheck::invalid_source_coordinates);
    assert(!reject.saved && store->stats().entries[6]==2);
  }
  // Pulse storage is live again after the FIFO lease. No extra allocation.
  for(unsigned i=0;i<1024;++i)workspace->pulses()[i]=int32_t(i+1);
  assert(workspace->pulses()[1023]==1024);
  assert(store->save_rf(false,0,100,124,433420000,workspace->pulses(),nullptr,1024));
  {
    RetainedCaptureWorkspace::FifoLease lease(*workspace);
    LegacyFifoDetailSink reject(*store,key+3,124);
    w.size=385;
    assert(dispatch_retained_fifo(lease.stage(),7,45,124000,w,reject)==CaptureCheck::invalid_raw);
    assert(!reject.saved);
  }
  workspace->pulses()[0]=-123;
  assert(workspace->pulses()[0]==-123);
  // Common stage and original pulse storage coexist; reuse the stage
  // across all three radio IDs without retaining borrowed views.
  auto stage=std::make_unique<RetainedCaptureStage>();
  auto pulse_store=std::make_unique<DetailStore>();
  assert(pulse_store->configure(2,128));
  assert(pulse_store->stats().capacity[4]==384*1024*2/100-128);
  assert(pulse_store->stats().capacity[0]==512*1024*2/100);
  assert(pulse_store->stats().capacity[6]==256*1024*2/100);
  for(unsigned radio=0;radio<2;++radio){
    for(unsigned i=0;i<1024;++i)workspace->pulses()[i]=i%2?-int32_t(i+1):int32_t(i+1);
    const RmtRawMeta provenance{123456+radio,7+radio,42+radio};
    const uint64_t event=100+radio;
    const uint64_t pulse_key=(uint64_t(3)<<62)|event;
    const uint32_t freq=radio==0?433420000:433920000;
    LegacyPulseDetailSink sink(*pulse_store,pulse_key,124,false,provenance.callback_sequence);
    assert(dispatch_retained_pulses(*stage,7,event,radio,freq,workspace->pulses(),1024,
      radio?2:0,provenance,sink)==CaptureCheck::ok);
    assert(sink.saved);
    const auto& c=stage->staging();
    assert(c.raw.pulses()==workspace->pulses());
    assert(*c.identity.radio_id.value()==radio && *c.identity.rx_epoch.value()==7+radio);
    assert(*c.time.time_basis.value()=="rmt_completion_callback");
    assert(*c.time.observed_at_us.value()==123456+radio);
    assert(!c.time.duration_us.value() && !c.quality.rssi_last_dbm.value());
    assert(!c.raw_metadata.bit_count.value());
    assert(*c.integrity.saturation.value()==bool(radio));
    auto snapshot=std::make_unique<DetailSnapshot>();
    assert(pulse_store->copy(radio,radio,pulse_key,snapshot.get()));
    RfDetailMeta meta{};
    RmtRawMeta copied{};
    std::memcpy(&meta,snapshot->bytes.data(),sizeof(meta));
    assert(meta.frequency_hz==freq && meta.count==1024);
    assert(std::memcmp(snapshot->bytes.data()+sizeof(meta),workspace->pulses(),4096)==0);
    std::memcpy(&copied,snapshot->bytes.data()+sizeof(meta)+4096,sizeof(copied));
    assert(copied.epoch==provenance.epoch && copied.completion_us==provenance.completion_us &&
           copied.callback_sequence==provenance.callback_sequence);
    LegacyPulseDetailSink reject(*pulse_store,pulse_key+20,124,false,42);
    assert(dispatch_retained_pulses(*stage,0,event,radio,freq,workspace->pulses(),1024,
      0,provenance,reject)==CaptureCheck::missing_identity);
    assert(!reject.saved);
  }
  w.size=4;w.trigger_offset=102;
  Inspect inspect;
  assert(dispatch_retained_fifo(*stage,7,42,123456,w,inspect)==CaptureCheck::ok);
  assert(inspect.called);
  assert(workspace->pulses()[1023]==-1024);
  std::printf("Host shared staging: %zu bytes\n",sizeof(RetainedCaptureWorkspace));
}
'''

class UniversalBridgeTests(unittest.TestCase):
    def test_fifo_compatibility_and_shared_scratch(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp)/"bridge.cpp"
            exe = Path(tmp)/"bridge"
            src.write_text(CPP)
            subprocess.run(["g++","-std=c++17","-Wall","-Wextra","-Werror","-pthread",
                            "-I",str(ROOT/"firmware/main"),
                            "-I",str(ROOT/"firmware/components/rflink_radio_hal/include"),
                            str(src),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True)

if __name__ == "__main__":
    unittest.main()
