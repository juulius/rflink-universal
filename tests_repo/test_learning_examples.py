"""Learning from retained captures: actual C++ evidence projection and browser policy."""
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
  e.radio=1;e.stream=0;e.sequence=8;e.uptime_ms=1000;e.correlation_id=4;
  e.flags=kUnified433Capture;e.profile=4;e.code=uint16_t(LogCode::doorbell32_candidate);
  int32_t original[]={400,-20,500,-600,700,-40,800,-600};
  e.count=8;e.rx_decoder_count=7; // 400+20+500, -600,700,-40,800,-600, idle
  DetailSnapshot d{};
  d.format=DetailFormat::pulses;
  RfDetailMeta m{};m.count=e.count;m.frequency_hz=433920000;m.uptime_ms=e.uptime_ms;
  d.size=sizeof(m)+sizeof(original)+sizeof(RmtRawMeta);
  std::memcpy(d.bytes.data(),&m,sizeof(m));
  std::memcpy(d.bytes.data()+sizeof(m),original,sizeof(original));
  int32_t scratch[1024]{};
  std::string values;
  assert(learning_values(e,d,scratch,1024,values));
  assert(values=="920,-600,700,-40,800,-600,5000");
  assert(std::memcmp(d.bytes.data()+sizeof(m),original,sizeof(original))==0);
  ++e.rx_decoder_count;assert(!learning_values(e,d,scratch,1024,values));
  --e.rx_decoder_count;e.profile=512;assert(!learning_values(e,d,scratch,1024,values));
  e.profile=4;e.code=uint16_t(LogCode::rmt_raw_capture);e.value=2;
  assert(!learning_values(e,d,scratch,1024,values));
  e.value=0;e.stream=1;assert(!learning_values(e,d,scratch,1024,values));
  e={};e.radio=2;e.stream=1;e.count=63;e.correlation_id=9;e.uptime_ms=1000;
  e.code=uint16_t(LogCode::unknown_packet);
  m.count=63;m.frequency_hz=868299900;m.uptime_ms=e.uptime_ms;
  d={};d.format=DetailFormat::packet;d.size=sizeof(m)+63;
  std::memcpy(d.bytes.data(),&m,sizeof(m));std::memset(d.bytes.data()+sizeof(m),106,63);
  assert(learning_values(e,d,scratch,1024,values));
  assert(values.size()==251 && values.substr(0,7)=="106,106");
  e.code=uint16_t(LogCode::rx868_fifo_stream_raw);
  assert(!learning_values(e,d,scratch,1024,values));
  e.code=uint16_t(LogCode::unknown_packet);d.format=DetailFormat::fifo_stream;
  assert(!learning_values(e,d,scratch,1024,values));
}
'''
class LearningTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("g++"),"g++ required")
    def test_retained_input_reconstruction(self):
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/"learn.cpp";exe=Path(tmp)/"learn"
            src.write_text(CPP)
            build=subprocess.run(["g++","-std=c++17","-Wall","-Wextra","-Werror",
                "-I"+str(FW/"main"),"-I"+str(FW/"components/rflink_decoder_core/include"),
                "-I"+str(FW/"components/rflink_radio_hal/include"),
                str(src),"-pthread","-o",str(exe)],capture_output=True,text=True,timeout=60)
            self.assertEqual(build.returncode,0,build.stderr)
            ran=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(ran.returncode,0,ran.stderr)

    @unittest.skipUnless(shutil.which("node"),"node required")
    def test_browser_selection_policy(self):
        for folder in (FW/"main/webui",ROOT/"rflink_builder/static/rflink_web"):
            js=(folder/"app.js").read_text()
            policy=js[js.index("let learningExamples="):js.index("function refreshLearningTray()")]
            script=policy+r'''
const assert=require("assert");
const a={boot_id:7,radio:1,kind:"raw",sequence:1,uptime_ms:1000,values:"500,-500"};
assert.equal(validateLearningExample([],a,"pressed"),"");
assert(validateLearningExample([{...a,action:"pressed"}],a,"pressed"));
assert(validateLearningExample([{...a,action:"pressed"}],{...a,sequence:2,uptime_ms:1100},"pressed"));
assert(validateLearningExample([{...a,action:"pressed"}],{...a,sequence:2,boot_id:8,uptime_ms:11000},"pressed"));
assert.equal(validateLearningExample([{...a,action:"pressed"}],{...a,sequence:2,uptime_ms:11000},"pressed"),"");
assert.equal(learningText([{...a,action:"pressed"}]),"pressed: 500,-500");
'''
            result=subprocess.run(["node","-e",script],capture_output=True,text=True,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)
            self.assertIn("Add as decoder example",js)
            self.assertIn("learn=1",js)
        web=(FW/"main/rflink_web_ota.cpp").read_text()
        self.assertIn("boot!=rflink::time_boot_id()",web)
        self.assertIn("learning_values(e,d,workspace->pulses",web)
