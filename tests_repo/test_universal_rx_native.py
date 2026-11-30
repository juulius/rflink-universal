"""Schema-to-native field parity and hardware-independent sink tests."""
import json
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HEADER_DIR = ROOT / "firmware/components/rflink_radio_hal/include"
HEADER = HEADER_DIR / "rflink_universal_rx.hpp"


class NativeUniversalRxTests(unittest.TestCase):
    def test_schema_parity(self):
        capture = json.loads((ROOT / "schemas/rx_capture_v2.json").read_text())["properties"]
        health = json.loads((ROOT / "schemas/rx_health_v1.json").read_text())["properties"]
        self.assertEqual(health["quality"], capture["quality"])
        groups = {
            "RxIdentity": capture["identity"], "RxRf": capture["rf"],
            "RxTime": capture["time"], "RxQuality": capture["quality"],
            "RxIntegrity": capture["integrity"],
            "RxRawMetadata": {"properties": {k:v for k,v in capture["raw"]["properties"].items() if k != "data"}},
        }
        groups.update({"RxHealth" + "".join(part.title() for part in key.split("_")): spec
                       for key,spec in health.items() if key not in ("schema","quality")})
        source = HEADER.read_text()
        types = {"string":"Text", "integer":"uint64_t", "number":"double", "boolean":"bool"}
        for name, spec in groups.items():
            body = re.search(r"struct " + name + r" \{(.*?)\n\};", source, re.S)
            self.assertIsNotNone(body, name)
            actual = {field: kind for kind, field in re.findall(r"Field<(\w+)> (\w+);",body.group(1))}
            expected = {field: types[definition["properties"]["value"]["anyOf"][0]["type"]]
                        for field,definition in spec["properties"].items()}
            self.assertEqual(actual, expected, name)
        enum = re.search(r"enum class State : uint8_t \{(.*?)\};",source,re.S)
        self.assertEqual(set(re.findall(r"\w+",enum.group(1))),
                         set(capture["quality"]["properties"]["rssi_last_dbm"]["properties"]["state"]["enum"]))

    def test_native_sink_and_values(self):
        code = r'''
#include "rflink_universal_rx.hpp"
#include <cassert>
#include <limits>
using namespace rflink::universal;
class Sink : public RxCaptureSink {
 public:
  unsigned captures=0;
  void on_capture(const RxCapture& c) override {
    assert(c.identity.radio_id.value());
    if(c.raw.kind()==EvidenceKind::signed_pulses_us){
      assert(c.raw.pulses()[1]==-200 && !c.raw.bytes());
    }else{
      assert(c.raw.bytes()[0]==0xab && !c.raw.pulses());
    }
    ++captures;
  }
};
int main(){
  static RxCapture capture{};
  static RxHealth health{};
  Sink sink;
  const int32_t pulses[]={100,-200};
  const uint8_t bytes[]={0xab,0xcd};
  for(unsigned radio=0;radio<3;++radio){
    assert(capture.identity.radio_id.set(radio,State::reported,"fixture"));
    // The same sink accepts either raw type irrespective of radio index.
    capture.raw=RxRawView::pulses(pulses,2);
    sink.on_capture(capture);
    capture.raw=RxRawView::packed(EvidenceKind::fifo_bytes,bytes,2,16);
    sink.on_capture(capture);
    assert(!capture.quality.rssi_last_dbm.value());
  }
  assert(sink.captures==6);
  assert(capture.quality.rssi_last_dbm.set(-74.5,State::measured,"fixture"));
  assert(*capture.quality.rssi_last_dbm.value()==-74.5);
  assert(capture.quality.rssi_last_dbm.missing(State::not_measured,"no_samples"));
  assert(!capture.quality.rssi_last_dbm.value());
  assert(!capture.quality.rssi_last_dbm.set(std::numeric_limits<double>::quiet_NaN(),State::measured,"fixture"));
  assert(!capture.quality.rssi_last_dbm.set(0,State::unavailable,"fixture"));
  assert(!capture.quality.rssi_last_dbm.set(0,State::measured,""));
  assert(health.acquisition.dropped_bytes.set(0,State::reported,"fixture"));
  assert(*health.acquisition.dropped_bytes.value()==0);
  assert(!health.acquisition.dropped_bits.value());
  assert(health.identity.present.set(false,State::reported,"fixture"));
  assert(health.identity.present.value() && !*health.identity.present.value());
  assert(RxRawView::pulses(nullptr,1).kind()==EvidenceKind::none);
  assert(RxRawView::packed(EvidenceKind::demodulated_bits,bytes,2,17).kind()==EvidenceKind::none);
  assert(RxRawView::packed(EvidenceKind::demodulated_bits,bytes,2,13).bit_count()==13);
  assert(RxRawView::packed(EvidenceKind::fifo_bytes,bytes,2,13).kind()==EvidenceKind::none);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "fixture.cpp"
            exe = Path(tmp) / "fixture"
            src.write_text(code)
            subprocess.run(["g++","-std=c++17","-Wall","-Wextra","-Werror",
                            "-I",str(HEADER_DIR),str(src),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True)


if __name__ == "__main__":
    unittest.main()
