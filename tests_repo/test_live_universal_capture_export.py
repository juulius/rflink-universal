"""Exercise the actual retained-store -> common serializer -> Analyzer path."""
import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/"tools"))
from rf_replay import load_captures, _parse_capture, ReplayError

CPP=r'''
#include "rflink_retained_export.hpp"
#include <cassert>
#include <memory>
#include <iostream>
#include <string>
using namespace rflink;
using namespace rflink::universal;
static bool append(void* ctx,Text part){
  static_cast<std::string*>(ctx)->append(part.data(),part.size());return true;
}
static void emit(const RetainedExportWorkspace& w){
  std::string out;
  assert(w.write(append,&out));
  std::cout << out << '\n';
}
int main(){
  auto store=std::make_unique<DetailStore>();
  auto work=std::make_unique<RetainedExportWorkspace>();
  static_assert(sizeof(RetainedCaptureStage)<=4096);
  assert(work->stage.begin_identity(UINT32_MAX,UINT64_MAX,2));
  assert(*work->stage.capture().identity.boot_id.value()=="4294967295");
  assert(*work->stage.capture().identity.capture_id.value()==
    "retained-v1:4294967295:2:18446744073709551615");
  assert(work->stage.begin_identity(7,1,0));
  assert(*work->stage.capture().identity.boot_id.value()=="7");
  assert(*work->stage.capture().identity.capture_id.value()=="retained-v1:7:0:1");
  // Include a maximum-length pulse record in the smaller shared Noise arena.
  assert(store->configure(4));
  int32_t pulses[1024];
  for(unsigned i=0;i<1024;++i)pulses[i]=i%2?-int32_t(i+100):int32_t(i+100);
  constexpr uint64_t key=uint64_t(3)<<62;
  for(uint8_t radio=0;radio<2;++radio){
    LogRecord e{};
    e.sequence=10+radio;e.uptime_ms=125;e.radio=radio;e.stream=radio;
    e.flags=kUnified433Capture;e.count=1024;e.code=46;e.value=radio?2:0;
    const RmtRawMeta provenance{123456+uint64_t(radio),uint32_t(2+radio),uint32_t(42+radio)};
    assert(store->save_rf(radio==1,radio,key|e.sequence,e.uptime_ms,
      radio?433920000:433420000,pulses,nullptr,1024,false,0,0,0,nullptr,0,false,&provenance));
    assert(work->project(7,e,store.get(),1700000000125ULL));emit(*work);
    assert(*work->stage.capture().identity.callback_sequence.value()==42+uint64_t(radio));
  }
  LogRecord fifo{};
  fifo.sequence=12;fifo.uptime_ms=130;fifo.radio=2;fifo.code=58;
  fifo.count=4;fifo.correlation_id=4;
  FifoRawMeta m{};m.epoch=4;m.offset=100;m.trigger_offset=101;
  m.observed_us=130123;m.configured_frequency_hz=868299900;m.incomplete=1;
  const uint8_t bytes[]={0,0xAB,0xCD,0xFF};
  assert(store->save_fifo_stream(key|fifo.sequence,fifo.uptime_ms,bytes,4,m));
  assert(work->project(7,fifo,store.get(),1700000000130ULL));emit(*work);
  auto missing=fifo;missing.sequence=99;
  assert(work->project(7,missing,store.get()));emit(*work);
  assert(!work->stage.capture().raw.count());
  auto invalid=fifo;invalid.count=5;
  assert(work->project(7,invalid,store.get()));emit(*work);
  LogRecord system=fifo;system.stream=2;
  assert(!work->project(7,system,store.get()));
  assert(!work->project(0,fifo,store.get()));
}
'''

class UniversalLiveExportTests(unittest.TestCase):
    def test_retained_snapshot_to_analyzer(self):
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/"test.cpp"
            exe=Path(tmp)/"test"
            src.write_text(CPP)
            subprocess.run(["g++","-std=c++17","-Wall","-Wextra","-Werror","-pthread",
                            "-I",str(ROOT/"firmware/main"),
                            "-I",str(ROOT/"firmware/components/rflink_radio_hal/include"),
                            str(src),"-o",str(exe)],check=True)
            rows=[json.loads(line) for line in subprocess.check_output([str(exe)]).splitlines()]
            self.assertEqual(len(rows),5)
            schema=json.loads((ROOT/"schemas/rx_capture_v2.json").read_text())
            for row in rows:
                self.assertEqual(set(row),set(schema["required"]))
                for group, spec in schema["properties"].items():
                    if group=="schema":
                        self.assertEqual(row[group],spec["const"])
                        continue
                    self.assertEqual(set(row[group]),set(spec["required"]))
                    for name, field in row[group].items():
                        self.assertEqual(set(field),{"value","unit","state","method","reason"})
                        self.assertEqual(field["unit"],spec["properties"][name]["properties"]["unit"]["const"])
                self.assertIsNone(row["quality"]["rssi_last_dbm"]["value"])
                self.assertIsNone(row["time"]["duration_us"]["value"])
            a,b,c,missing,invalid=rows
            self.assertEqual(a["raw"]["data"]["value"],[(-1 if i%2 else 1)*(i+100) for i in range(1024)])
            self.assertEqual(b["identity"]["callback_sequence"]["value"],43)
            self.assertEqual(b["integrity"]["capture_state"]["value"],"incomplete")
            self.assertEqual(c["raw"]["data"]["value"],"00ABCDFF")
            self.assertEqual(c["time"]["observed_at_us"]["value"],130123)
            self.assertEqual(c["rf"]["frequency_hz"]["value"],868299900)
            self.assertEqual(c["identity"]["capture_id"]["value"],"retained-v1:7:2:12")
            self.assertIsNone(c["identity"]["callback_sequence"]["value"])
            self.assertEqual(missing["retention"]["reason"]["value"],"not_retained_or_overwritten")
            self.assertEqual(missing["raw"]["data"]["state"],"unavailable")
            self.assertIsNone(missing["raw"]["data"]["value"])
            self.assertEqual(invalid["raw"]["data"]["state"],"invalid")
            self.assertIsNone(invalid["raw"]["data"]["value"])
            for index, row in enumerate(rows[:3]):
                parsed=_parse_capture(row)
                self.assertEqual(parsed["radio"],index)
                self.assertEqual(parsed["retained_capture_id"],row["identity"]["capture_id"]["value"])
                with self.assertRaises(ReplayError):
                    _parse_capture(row,{"sequence":999})
            path=Path(tmp)/"capture.csv"
            with path.open("w",newline="") as stream:
                writer=csv.DictWriter(stream,fieldnames=["record_type","detail_state","detail_json",
                    "detail_type","radio","code","boot_id","sequence","uptime_ms"])
                writer.writeheader()
                for row in rows[:4]:
                    ident=row["identity"]
                    radio=ident["radio_id"]["value"]
                    writer.writerow(dict(record_type="event",detail_type="rflink-rx-capture-v2",
                        detail_state="retained" if row is not missing else "not_retained_or_overwritten",
                        detail_json=json.dumps(row),radio=radio,code=58 if radio==2 else 46,
                        boot_id=7,sequence=ident["event_sequence"]["value"],uptime_ms=130))
            captures,counters,issues=load_captures(path)
            self.assertEqual(len(captures),3)
            self.assertEqual(counters["missing_or_expired_rf_details"],1)
            self.assertEqual(issues,[])
            self.assertEqual(captures[2]["capture_id"],_parse_capture(c)["capture_id"])
            single=Path(tmp)/"capture.json"
            single.write_text(json.dumps(missing))
            captures,counters,issues=load_captures(single)
            self.assertEqual(captures,[])
            self.assertEqual(counters["missing_or_expired_rf_details"],1)
            self.assertEqual(issues,[])

    def test_existing_routes_and_builder_mode(self):
        web=(ROOT/"firmware/main/rflink_web_ota.cpp").read_text()
        self.assertIn("emit_universal_csv_row(req,row,*workspace)",web)
        self.assertIn("universal_raw_capture_get(req",web)
        self.assertIn("writer.csv_quotes=true",web)
        self.assertIn("workspace->project(rflink::time_boot_id()",web)
        for directory in ("firmware/main/webui","rflink_builder/static/rflink_web"):
            html=(ROOT/directory/"index.html").read_text()
            js=(ROOT/directory/"app.js").read_text()
            self.assertIn('id="log-universal-format"',html)
            self.assertIn("rx_schema','2'",js)
        self.assertEqual((ROOT/"tools/rf_replay.py").read_bytes(),
                         (ROOT/"rflink_builder/replay_tools/rf_replay.py").read_bytes())

if __name__=="__main__":
    unittest.main()
