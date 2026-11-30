"""Parse real native JSON and compare every group, field, unit and state."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HEADER_DIR = ROOT / "firmware/components/rflink_radio_hal/include"

CPP = r'''
#include "rflink_universal_rx_json.hpp"
#include <cassert>
#include <iostream>
#include <string>
using namespace rflink::universal;

static bool append(void* ctx,Text s) {
  static_cast<std::string*>(ctx)->append(s.data(),s.size());
  return true;
}
static bool refuse(void*,Text) {return false;}
static void emit(const RxCapture& c) {
  std::string out;
  assert(serialize_capture_json(c,append,&out));
  std::cout << out << '\n';
}
int main() {
  static RxCapture c;
  const int32_t pulses[]={100,-200,300,INT32_MIN};
  const uint8_t bytes[]={0x00,0xab,0xff};
  for(unsigned radio=0;radio<3;++radio) {
    c=RxCapture{};
    assert(c.identity.capture_id.set("fixture\"\\\n",State::reported,"fixture"));
    assert(c.identity.boot_id.set("boot",State::reported,"fixture"));
    assert(c.identity.radio_id.set(radio,State::reported,"fixture"));
    assert(c.identity.capture_sequence.set(radio+1,State::reported,"fixture"));
    assert(c.identity.rx_epoch.set(0,State::reported,"fixture"));
    assert(c.rf.frequency_hz.set(radio==0?433420000:radio==1?433920000:868300000,State::reported,"fixture"));
    assert(c.quality.rssi_last_dbm.set(-74.5+radio,State::measured,"sample", "nominal_offset"));
    assert(c.quality.noise_floor_dbm.missing(State::not_measured,"no_idle_baseline"));
    assert(c.quality.rssi_sample_count.set(1,State::reported,"fixture"));
    assert(c.quality.rssi_missed_samples.set(0,State::reported,"fixture"));
    assert(c.integrity.truncation.set(false,State::reported,"fixture"));
    assert(c.identity.profile_id.set("UTF-8 \xc3\xa9",State::reported,"fixture"));
    assert(c.time.observed_at_us.set(UINT64_MAX,State::reported,"fixture"));
    c.raw=radio==2?RxRawView::packed(EvidenceKind::fifo_bytes,bytes,3):RxRawView::pulses(pulses,4);
    std::string before;
    assert(!serialize_capture_json(c,append,&before) && before.empty());
    assert(finalize_capture(c)==CaptureCheck::ok);
    emit(c);
    assert(!serialize_capture_json(c,refuse,nullptr));
    assert(!serialize_capture_json(c,nullptr,nullptr));
  }
  // Also cover non-byte-aligned demodulated evidence without masking the
  // original stored padding bits.
  c.raw=RxRawView::packed(EvidenceKind::demodulated_bits,bytes,3,21);
  c.raw_metadata=RxRawMetadata{};
  assert(finalize_capture(c)==CaptureCheck::ok);
  emit(c);
  assert(c.identity.profile_id.set("\xc0\xaf",State::reported,"fixture"));
  std::string invalid;
  assert(!serialize_capture_json(c,append,&invalid));
  static RxHealth h;
  assert(h.identity.radio_id.set(2,State::reported,"fixture"));
  assert(h.identity.counter_scope.set("boot",State::reported,"fixture"));
  assert(h.identity.present.set(false,State::reported,"fixture"));
  assert(h.acquisition.dropped_bytes.set(0,State::reported,"fixture"));
  assert(h.quality.rssi_last_dbm.set(-80.25,State::estimated,"fixture"));
  std::string out;
  assert(serialize_health_json(h,append,&out));
  std::cout << out << '\n';
  assert(!serialize_health_json(h,refuse,nullptr));
  // Enforce the writer's bound even if a future schema expands.
  RxJsonWriter limit(append,&out);
  for(unsigned i=0;i<kMaxUniversalJsonBytes+1;++i)limit.put("x");
  assert(!limit.good());
}
'''


class UniversalJsonTests(unittest.TestCase):
    def assert_envelope(self, obj, schema):
        self.assertEqual(set(obj), set(schema["required"]))
        for group, spec in schema["properties"].items():
            if group == "schema":
                self.assertEqual(obj[group], spec["const"])
                continue
            self.assertEqual(set(obj[group]), set(spec["required"]))
            for name, f in obj[group].items():
                p = spec["properties"][name]["properties"]
                self.assertEqual(set(f), set(p), (group, name))
                self.assertEqual(f["unit"], p["unit"]["const"], (group, name))
                self.assertIn(f["state"], p["state"]["enum"])
                if f["state"] in ("measured","estimated","reported","derived"):
                    self.assertIsNotNone(f["value"])
                    self.assertTrue(f["method"])
                    allowed = p["value"]["anyOf"][0]
                    choices = allowed.get("anyOf", [allowed])
                    kinds = {"integer": (int,), "number": (int,float), "string": (str,),
                             "boolean": (bool,), "array": (list,), "object": (dict,)}
                    self.assertTrue(any(type(f["value"]) in kinds[x["type"]] for x in choices),
                                    (group,name,f))
                else:
                    self.assertIsNone(f["value"])
                    self.assertTrue(f["reason"])

    def test_native_json_parity_and_payload(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp)/"fixture.cpp"
            exe = Path(tmp)/"fixture"
            src.write_text(CPP)
            subprocess.run(["g++","-std=c++17","-Wall","-Wextra","-Werror",
                            "-I",str(HEADER_DIR),str(src),"-o",str(exe)],check=True)
            rows = [json.loads(line) for line in subprocess.check_output([str(exe)]).splitlines()]
        self.assertEqual(len(rows),5)
        capture_schema = json.loads((ROOT/"schemas/rx_capture_v2.json").read_text())
        health_schema = json.loads((ROOT/"schemas/rx_health_v1.json").read_text())
        for radio, c in enumerate(rows[:4]):
            self.assert_envelope(c,capture_schema)
            self.assertEqual(c["identity"]["radio_id"]["value"],min(radio,2))
            self.assertEqual(c["identity"]["capture_id"]["value"],"fixture\"\\\n")
            self.assertEqual(c["identity"]["profile_id"]["value"],"UTF-8 é")
            self.assertEqual(c["time"]["observed_at_us"]["value"],2**64-1)
            self.assertEqual(c["quality"]["rssi_last_dbm"]["value"],-74.5+min(radio,2))
            self.assertEqual(c["quality"]["rssi_sample_count"]["value"],1)
            self.assertEqual(c["quality"]["rssi_missed_samples"]["value"],0)
            self.assertEqual(c["quality"]["noise_floor_dbm"]["reason"],"no_idle_baseline")
            self.assertIsNone(c["quality"]["snr_estimate_db"]["value"])
            self.assertIs(c["integrity"]["truncation"]["value"],False)
            self.assertIsNone(c["decode"]["protocol"]["value"])
            self.assertEqual(c["decode"]["protocol"]["reason"],"downstream_not_attached")
            self.assertIsNone(c["retention"]["raw_state"]["value"])
            self.assertEqual(c["raw"]["data"]["value"],[100,-200,300,-2**31] if radio<2 else "00ABFF")
            self.assertEqual(c["raw"]["bit_count"]["value"],None if radio<2 else 24 if radio==2 else 21)
        h = rows[4]
        self.assert_envelope(h,health_schema)
        self.assertEqual(h["acquisition"]["dropped_bytes"]["value"],0)
        self.assertIsNone(h["acquisition"]["dropped_bits"]["value"])
        self.assertIs(h["identity"]["present"]["value"],False)
        self.assertEqual(h["quality"]["rssi_last_dbm"]["value"],-80.25)
        self.assertEqual(set(h["quality"]),set(rows[0]["quality"]))


if __name__ == "__main__":
    unittest.main()
