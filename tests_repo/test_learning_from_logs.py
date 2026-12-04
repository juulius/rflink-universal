"""Actual retained-sample reconstruction and negative cases."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
FW=ROOT/"firmware"
CPP=r'''
#include "rflink_learning_sample.hpp"
#include <cassert>
using namespace rflink;
int main(){
  LogRecord e{};
  e.sequence=12;e.correlation_id=4;e.radio=1;e.stream=0;
  e.flags=kUnified433Capture;e.code=static_cast<uint16_t>(LogCode::doorbell32_candidate);
  int32_t raw[]={500,-10,500,-450,500,-450,500,-450};
  e.count=8;e.rx_decoder_count=7;
  DetailSnapshot d{};
  d.format=DetailFormat::pulses;
  RfDetailMeta m{};m.count=8;m.frequency_hz=433920000;
  d.size=sizeof(m)+sizeof(raw)+sizeof(RmtRawMeta);
  std::memcpy(d.bytes.data(),&m,sizeof(m));
  std::memcpy(d.bytes.data()+sizeof(m),raw,sizeof(raw));
  std::vector<int32_t> v;
  assert(learning_sample_values(e,d,v));
  assert((v==std::vector<int32_t>{1010,-450,500,-450,500,-450,5000}));
  e.rx_decoder_count=8;assert(!learning_sample_values(e,d,v));
  e.rx_decoder_count=7;e.stream=1;assert(!learning_sample_values(e,d,v));
  e.stream=0;e.correlation_id=0;assert(!learning_sample_values(e,d,v));
  e.radio=2;e.correlation_id=5;e.flags=0;e.count=63;
  e.code=static_cast<uint16_t>(LogCode::unknown_packet);
  m.count=63;m.frequency_hz=868299900;
  d.format=DetailFormat::packet;d.size=sizeof(m)+63;
  std::memcpy(d.bytes.data(),&m,sizeof(m));
  std::memset(d.bytes.data()+sizeof(m),0x6a,63);
  assert(learning_sample_values(e,d,v)&&v.size()==63&&v[0]==106);
  d.format=DetailFormat::fifo_stream;assert(!learning_sample_values(e,d,v));
  e.code=static_cast<uint16_t>(LogCode::rx868_fifo_stream_raw);
  assert(!learning_event_eligible(e));
}
'''
class LearningFromLogs(unittest.TestCase):
    @unittest.skipUnless(shutil.which("g++"),"g++ required")
    def test_exact_input(self):
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/"test.cpp";exe=Path(tmp)/"test"
            src.write_text(CPP)
            built=subprocess.run(["g++","-std=c++17","-Wall","-Wextra","-Werror",
                "-I"+str(FW/"main"),"-I"+str(FW/"components/rflink_radio_hal/include"),
                str(src),"-o",str(exe)],capture_output=True,text=True,timeout=60)
            self.assertEqual(built.returncode,0,built.stderr)
            ran=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(ran.returncode,0,ran.stderr)
    def test_existing_routes_and_both_views(self):
        web=(FW/"main/rflink_web_ota.cpp").read_text()
        self.assertIn("boot!=rflink::time_boot_id()",web)
        self.assertIn("learning_sample_values(event,*detail,values)",web)
        for folder in (FW/"main/webui",ROOT/"rflink_builder/static/rflink_web"):
            js=(folder/"app.js").read_text()
            self.assertIn("Add as learning example",js)
            self.assertIn("s.sequence===frame.sequence",js)
            self.assertIn("Math.abs(s.uptime_ms-frame.uptime_ms)<2000",js)
            self.assertIn("useLearningExamples",js)
