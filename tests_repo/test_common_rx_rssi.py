"""Common RSSI association and retained evidence regression, not RF validation."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/"tools"))
from rf_replay import _parse_capture, _safe_rssi_quality

CPP=r'''
#include "rflink_retained_export.hpp"
#include <cassert>
#include <memory>
#include <iostream>
using namespace rflink;
using namespace rflink::universal;

static bool append(void* ctx,Text part){
  static_cast<std::string*>(ctx)->append(part.data(),part.size());return true;
}
static void emit(const RetainedExportWorkspace& w){
  std::string out;assert(w.write(append,&out));std::cout << out << '\n';
}
int main(){
  assert(nominal_rssi_x2(0xd8)==-188);
  assert(nominal_rssi_x2(0x10)==-132);
  assert(nominal_rssi_x2(0x80)==-276);
  assert(nominal_rssi_x2(0x7f)==-21);
  RssiHistory cadence;
  assert(!cadence.due(10000,1,true));
  assert(!cadence.due(209999,1,true));
  assert(cadence.due(210000,1,true));
  cadence.record(210000,210050,1,1,true,0xd8,false);
  assert(!cadence.due(229999,1,false));
  assert(cadence.due(230000,1,false));
  cadence.record(230000,230050,1,2,true,0x10,true);
  assert(!cadence.due(250000,1,true));
  assert(cadence.due(250000,1,false));
  cadence.record(250000,250050,1,3,false,0,true);
  assert(cadence.status().samples==2 && cadence.status().eligible_samples==1);
  assert(cadence.status().missed==1 && cadence.status().eligible_missed==1);
  assert(cadence.fifo(1,1,3).count==1 && cadence.fifo(1,1,3).missed==1);
  assert(!cadence.due(270000,2,false));
  assert(cadence.fifo(1,1,3).count==0);
  RssiHistory h;
  assert(!h.due(10000,7));
  assert(!h.due(29999,7));
  assert(h.due(30000,7));h.record(30000,30050,7,100,true,0xd8);
  assert(h.due(50000,7));h.record(50000,50030,7,110,true,0x10);
  assert(h.due(70000,7));h.record(70000,70030,7,120,false,0);
  assert(h.due(90000,7));h.record(90000,90030,7,130,true,0x10,false);
  const int32_t pulses[]={30000,-25000,25000};
  // Estimated interval [20000,95000], contains all four time samples.
  const auto pulse=h.pulses(7,100000,pulses,3,true);
  assert(pulse.count==3 && pulse.missed==1 && pulse.min_x2==-188 && pulse.max_x2==-132);
  assert(pulse.first_us==30000 && pulse.last_us==90030);
  const auto fifo=h.fifo(7,100,40);
  assert(fifo.count==2 && fifo.missed==1 && fifo.sum_x2==-320);
  assert(h.fifo(8,100,40).count==0);
  assert(h.fifo(7,130,10).count==0);
  assert(h.pulses(7,100000,pulses,3,false).count==0);
  const int32_t tiny[]={500,-1000};
  assert(h.pulses(7,100000,tiny,2,true).count==0);
  assert(!h.due(110000,8));
  assert(h.fifo(7,100,40).count==0 && !h.status().valid);
  assert(h.status().samples==3 && h.status().missed==1);
  RxQuality unavailable;
  RssiEvidence busy{};busy.association=RssiAssociation::fifo_service_coordinate;busy.lookup_unavailable=true;
  project_rssi(unavailable,busy);
  assert(!unavailable.rssi_sample_count.value() && unavailable.rssi_last_dbm.state()==State::unavailable);

  auto store=std::make_unique<DetailStore>();
  auto work=std::make_unique<RetainedExportWorkspace>();
  assert(store->configure(4));
  constexpr uint64_t key=uint64_t(3)<<62;
  for(uint8_t radio=0;radio<2;++radio){
    LogRecord e{};e.radio=radio;e.sequence=10+radio;e.code=46;e.flags=kUnified433Capture;
    e.count=3;e.uptime_ms=100;e.stream=radio;
    RmtRawMeta meta{100000,7,42,pulse};
    if(radio==1){meta.rssi={};meta.rssi.association=RssiAssociation::rmt_estimated_interval;}
    assert(store->save_rf(false,radio,key|e.sequence,100,radio?433920000:433420000,
      pulses,nullptr,3,false,0,0,0,nullptr,0,false,&meta));
    assert(work->project(7,e,store.get()));emit(*work);
  }
  LogRecord e{};e.radio=2;e.sequence=12;e.code=58;e.count=4;e.correlation_id=7;e.uptime_ms=100;
  const uint8_t bytes[]={0x00,0xab,0xcd,0xff};
  FifoRawMeta meta{};meta.offset=100;meta.trigger_offset=101;meta.epoch=7;
  meta.configured_frequency_hz=868299900;meta.observed_us=100000;meta.rssi=fifo;
  assert(store->save_fifo_stream(key|e.sequence,100,bytes,4,meta));
  assert(work->project(7,e,store.get()));emit(*work);
  assert(sizeof(RetainedExportWorkspace)<=16*1024);
}
'''

class CommonRssiTests(unittest.TestCase):
    def test_association_storage_and_analyzer(self):
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/"test.cpp"
            exe=Path(tmp)/"test"
            src.write_text(CPP)
            subprocess.run(["g++","-std=c++17","-Wall","-Wextra","-Werror","-pthread",
                            "-I",str(ROOT/"firmware/main"),
                            "-I",str(ROOT/"firmware/components/rflink_radio_hal/include"),
                            str(src),"-o",str(exe)],check=True)
            a,b,c=[json.loads(line) for line in subprocess.check_output([str(exe)]).splitlines()]
        self.assertEqual(a["quality"]["rssi_sample_count"]["value"],3)
        self.assertEqual(a["quality"]["rssi_min_dbm"]["value"],-94)
        self.assertEqual(a["quality"]["rssi_max_dbm"]["value"],-66)
        self.assertEqual(a["quality"]["rssi_last_dbm"]["state"],"estimated")
        self.assertEqual(b["quality"]["rssi_sample_count"]["value"],0)
        self.assertIsNone(b["quality"]["rssi_last_dbm"]["value"])
        self.assertEqual(c["quality"]["rssi_mean_dbm"]["value"],-80)
        for obj in (a,b,c):
            self.assertIsNone(obj["quality"]["noise_floor_dbm"]["value"])
            self.assertIsNone(obj["quality"]["snr_estimate_db"]["value"])
            result=_parse_capture(obj)
            self.assertEqual(result["rx_quality"]["rssi_sample_count"],obj["quality"]["rssi_sample_count"])
        fake={"rssi_last_dbm":dict(a["quality"]["rssi_last_dbm"],method="private")}
        self.assertEqual(_safe_rssi_quality(fake),{})
        self.assertEqual((ROOT/"tools/rf_replay.py").read_bytes(),
                         (ROOT/"rflink_builder/replay_tools/rf_replay.py").read_bytes())

if __name__=="__main__":
    unittest.main()
