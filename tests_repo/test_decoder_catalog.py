"""Read-only decoder catalog: actual C++ projection plus local/Ingress wiring."""
import json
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
#include "rflink_decoder_catalog.hpp"
#include <cassert>
#include <iostream>
using namespace rflink;
int main(){
  UserLibrary lib;
  std::string error;
  std::vector<CapturedFrame> samples;
  for(int d:{-5,0,5}){
    CapturedFrame f{};
    f.channel=1;f.kind=FrameKind::RAW;f.label="private_action";
    f.raw={500+d,-450,500+d,-450,500+d,-450,500+d,-450};
    samples.push_back(f);
  }
  UserDecoder recipe;
  assert(UserLibrary::codebook("user_private_id","Private Name",samples,recipe,error));
  assert(lib.upsert_decoder(recipe,error));
  CatalogReceivers streaming{true,false,{{true,true,true}},{{433420000u,433920000u,868299900u}},true};
  CatalogReceivers packet{true,true,{{true,true,true}},{{433420000u,433920000u,868299900u}}};
  std::cout<<decoder_catalog_json(streaming,&lib,1,false)<<"\n";
  assert(lib.enable_decoder("user_private_id",true,error));
  std::cout<<decoder_catalog_json(packet,&lib,1,true)<<"\n";
  std::cout<<decoder_catalog_json(streaming,nullptr,4,false)<<"\n";
  assert(decoder_catalog_json({},&lib,1,true)=="null");
}
'''
class DecoderCatalogTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("g++"),"g++ required")
    def test_actual_catalog_and_privacy(self):
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/"catalog.cpp";exe=Path(tmp)/"catalog"
            src.write_text(CPP)
            build=subprocess.run(["g++","-std=c++17","-Wall","-Wextra","-Werror",
                "-I"+str(FW/"main"),"-I"+str(CORE/"include"),"-I"+str(HAL/"include"),
                str(src),str(CORE/"src/rflink_user_library.cpp"),str(CORE/"src/rflink_user_vm.cpp"),
                "-o",str(exe)],capture_output=True,text=True,timeout=60)
            self.assertEqual(build.returncode,0,build.stderr)
            ran=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(ran.returncode,0,ran.stderr)
            stream,packet,invalid=map(json.loads,ran.stdout.splitlines())
            self.assertEqual(len(stream["entries"]),7)
            rows={r["id"]:r for r in stream["entries"]}
            self.assertTrue(rows["ramses_ii"]["receiver_compatible"])
            self.assertTrue(rows["ramses_ii"]["receiver_listening"])
            self.assertEqual(rows["ramses_ii"]["phase"],"carrier_associated_window")
            self.assertFalse(rows["itho_rft"]["receiver_listening"])
            self.assertTrue(rows["doorbell32"]["receiver_listening"])
            self.assertEqual(rows["doorbell32"]["integrity"],"timing")
            self.assertEqual(rows["itho_rft"]["integrity"],"structural")
            self.assertFalse(rows["custom_1"]["configured_enabled"])
            self.assertFalse(rows["custom_1"]["installed"])
            self.assertEqual(set(rows["custom_1"]),set(rows["doorbell32"]))
            rows={r["id"]:r for r in packet["entries"]}
            self.assertTrue(rows["ramses_ii"]["receiver_listening"])
            self.assertTrue(rows["custom_1"]["installed"])
            self.assertTrue(rows["custom_1"]["receiver_listening"])
            self.assertFalse(invalid["custom_loaded"])
            self.assertEqual(len(invalid["entries"]),6)
            for private in ("user_private_id","Private Name","private_action","rx_source","identity_key"):
                self.assertNotIn(private,ran.stdout)

    def test_shared_local_ingress_view(self):
        for web in (FW/"main/webui",ROOT/"rflink_builder/static/rflink_web"):
            html=(web/"index.html").read_text()
            js=(web/"app.js").read_text()
            self.assertIn('data-page="decoders"',html)
            self.assertIn('data-view="decoders"',html)
            self.assertIn("decoder_catalog=1",js)
            self.assertIn("function renderDecoderCatalog(s)",js)
            self.assertIn("Needs packet framing",js)
            self.assertIn("name.textContent=d.name",js)
        web=(FW/"main/rflink_web_ota.cpp").read_text()
        self.assertIn("status_snapshot_json(false)",web)
        self.assertIn("decoder_catalog_json(receivers",web)
        self.assertIn("radio_ready?decoder_library_provider:nullptr",web)
