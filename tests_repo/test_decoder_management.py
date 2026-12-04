"""Host test for the actual saved-library edit policy and sample validation."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
FW=ROOT/"firmware"
CORE=FW/"components/rflink_decoder_core"
HAL=FW/"components/rflink_radio_hal"
CPP=r'''
#include "rflink_decoder_edit.hpp"
#include <cassert>
using namespace rflink;
int main(){
  UserLibrary lib;
  std::string error;
  const std::string samples="pressed: 495,-450,495,-450,495,-450,495,-450\n"
    "pressed: 500,-450,500,-450,500,-450,500,-450\n"
    "pressed: 505,-450,505,-450,505,-450,505,-450";
  assert(edit_decoder(lib,"create","user_test","Test",1,FrameKind::RAW,samples,false,error));
  const auto* d=lib.decoder("user_test");
  assert(d && !d->enabled && d->tx_source.empty() && d->samples.size()==3);
  assert(!edit_decoder(lib,"create","user_test","Duplicate",1,FrameKind::RAW,samples,false,error));
  assert(edit_decoder(lib,"enable","user_test","",255,FrameKind::RAW,"",false,error));
  assert(lib.decoder("user_test")->enabled);
  assert(!edit_decoder(lib,"replace","user_test","Test",1,FrameKind::RAW,samples,false,error));
  assert(!edit_decoder(lib,"remove","user_test","",255,FrameKind::RAW,"",false,error));
  assert(edit_decoder(lib,"rename","user_test","Renamed",255,FrameKind::RAW,"",false,error));
  assert(lib.decoder("user_test")->name=="Renamed" && lib.decoder("user_test")->enabled);
  assert(edit_decoder(lib,"disable","user_test","",255,FrameKind::RAW,"",false,error));
  assert(edit_decoder(lib,"replace","user_test","Replaced",0,FrameKind::RAW,samples,false,error));
  assert(lib.decoder("user_test")->radio==0 && !lib.decoder("user_test")->enabled);
  assert(!edit_decoder(lib,"replace","user_test","Bad",2,FrameKind::RAW,samples,false,error));
  assert(lib.decoder("user_test")->radio==0);
  assert(edit_decoder(lib,"remove","user_test","",255,FrameKind::RAW,"",false,error));
  std::string line="pressed:";
  for(int i=0;i<63;i++)line+=(i?",106":"106");
  const auto packet=line+"\n"+line+"\n"+line;
  assert(edit_decoder(lib,"create","user_packet","Packet",2,FrameKind::PACKET,packet,false,error));
  assert(!edit_decoder(lib,"enable","user_packet","",255,FrameKind::RAW,"",false,error));
  assert(edit_decoder(lib,"enable","user_packet","",255,FrameKind::RAW,"",true,error));
  std::vector<CapturedFrame> parsed;
  assert(!parse_decoder_samples("pressed: 0,1",1,FrameKind::RAW,parsed,error));
  assert(!parse_decoder_samples("pressed: 500,-450,",1,FrameKind::RAW,parsed,error));
  assert(!parse_decoder_samples("pressed: 256",2,FrameKind::PACKET,parsed,error));
}
'''
class DecoderManagementTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("g++"),"g++ required")
    def test_real_library_edit_policy(self):
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/"edit.cpp";exe=Path(tmp)/"edit"
            src.write_text(CPP)
            build=subprocess.run(["g++","-std=c++17","-Wall","-Wextra","-Werror",
                "-I"+str(FW/"main"),"-I"+str(CORE/"include"),"-I"+str(HAL/"include"),
                str(src),str(CORE/"src/rflink_user_library.cpp"),str(CORE/"src/rflink_user_vm.cpp"),
                "-o",str(exe)],capture_output=True,text=True,timeout=60)
            self.assertEqual(build.returncode,0,build.stderr)
            ran=subprocess.run([str(exe)],capture_output=True,text=True,timeout=15)
            self.assertEqual(ran.returncode,0,ran.stderr)

    def test_explicit_save_not_live_mutation(self):
        web=(FW/"main/rflink_web_ota.cpp").read_text()
        block=web.split("static esp_err_t decoder_manage_post(",1)[1].split("// Frontend-only audit",1)[0]
        self.assertIn("key_ok(req)",block)
        self.assertIn("UserLibraryNvs::load",block)
        self.assertIn("UserLibraryNvs::save(library,loaded.generation",block)
        self.assertIn("gen->valuedouble!=double(loaded.generation)",block)
        self.assertNotIn("install_user_library",block)
        self.assertNotIn("esp_restart",block)
        for folder in (FW/"main/webui",ROOT/"rflink_builder/static/rflink_web"):
            self.assertIn("decoder-key",(folder/"index.html").read_text())
            self.assertIn("decoderManage('create')",(folder/"app.js").read_text())
