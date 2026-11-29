from pathlib import Path
import importlib.util
import shutil
import subprocess
import sys
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]

class FifoRawWindowTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("g++"),"C++ compiler unavailable")
    def test_window_boundaries(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe=Path(tmp)/"raw"
            src=Path(tmp)/"test.cpp"
            src.write_text(r'''
#include "rflink_fifo_raw_window.hpp"
#include <cassert>
#include <vector>
using namespace rflink;
int main(){
  FifoRawCollector c;std::vector<FifoRawWindow> windows;
  auto emit=[&](const FifoRawWindow& w){windows.push_back(w);};
  auto feed=[&](uint32_t epoch,uint64_t offset,bool high){
    FifoStreamChunk x{};x.epoch=epoch;x.offset=offset;x.size=32;x.carrier_sample=high;
    for(size_t i=0;i<x.size;++i)x.bytes[i]=uint8_t(offset+i);
    c.consume(x,emit);
  };
  for(unsigned i=0;i<4;++i)feed(1,i*32,false);
  for(unsigned i=4;i<20;++i)feed(1,i*32,true);
  assert(windows.size()==1 && windows[0].size==384 && windows[0].offset==64);
  assert(windows[0].trigger_offset==128 && !windows[0].incomplete);
  for(size_t i=0;i<384;++i)assert(windows[0].bytes[i]==uint8_t(64+i));
  feed(1,640,false);feed(1,672,true);
  feed(2,0,true);
  assert(windows.size()==2 && windows[1].incomplete && windows[1].epoch==1);
  c.reset(emit);
  assert(windows.size()==3 && windows[2].epoch==2 && windows[2].offset==0);
  assert(windows[2].size==32 && windows[2].incomplete);
}
''')
            p=subprocess.run(["g++","-std=c++17","-Wall","-Wextra","-Werror",
                "-I"+str(ROOT/"firmware/main"),"-I"+str(ROOT/"firmware/components/rflink_radio_hal/include"),
                str(src),"-o",str(exe)],capture_output=True,text=True)
            self.assertEqual(p.returncode,0,p.stderr)
            p=subprocess.run([str(exe)],capture_output=True,text=True)
            self.assertEqual(p.returncode,0,p.stderr)

    def test_replay_format_is_observation_only(self):
        sys.path.insert(0,str(ROOT/"tools"))
        try:
            import rf_replay as replay
            obj={"radio":2,"format":"fifo_stream_hex","hex":"AA 55 12","stream_epoch":7,
                 "stream_offset":10,"trigger_offset":11,"incomplete":True}
            cap=replay._parse_capture(obj)
            out=replay.replay([cap])[0]
            self.assertEqual(out["stream_offset"],10)
            self.assertEqual(out["result"]["reason"],"fifo_stream_window_observation_only")
            self.assertFalse(out["result"]["protocol_verified"])
            with self.assertRaises(replay.ReplayError):
                replay._parse_capture(dict(obj,trigger_offset=13))
        finally:
            sys.path.pop(0)

    def test_mirrored_replay(self):
        self.assertEqual((ROOT/"tools/rf_replay.py").read_bytes(),
                         (ROOT/"rflink_builder/replay_tools/rf_replay.py").read_bytes())
