"""Host regression for the transport-independent native capture finalizer."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HEADER_DIR = ROOT / "firmware/components/rflink_radio_hal/include"


class UniversalCaptureFinalizerTests(unittest.TestCase):
    def test_native_finalizer(self):
        code = r'''
#include "rflink_universal_rx_finalize.hpp"
#include <cassert>
#include <cstdio>
using namespace rflink::universal;

class Sink : public RxCaptureSink {
 public:
  const RxCapture* seen=nullptr;
  unsigned calls=0;
  void on_capture(const RxCapture& c) override {
    seen=&c;
    ++calls;
    assert(c.raw_metadata.count.value());
    assert(*c.raw_metadata.count.value()==c.raw.count());
  }
};

static void init(RxCapture& c,unsigned radio, uint64_t seq) {
  // Fixture-only initialization; live code must reuse bounded caller-owned staging.
  c=RxCapture{};
  assert(c.identity.capture_id.set("fixture-capture",State::reported,"fixture"));
  assert(c.identity.boot_id.set("fixture-boot",State::reported,"fixture"));
  assert(c.identity.radio_id.set(radio,State::reported,"fixture"));
  assert(c.identity.capture_sequence.set(seq,State::reported,"fixture"));
  assert(c.identity.rx_epoch.set(0,State::reported,"fixture"));
  assert(c.rf.frequency_hz.set(433920000,State::reported,"fixture"));
}
int main() {
  static RxCapture c{};
  Sink sink;
  const int32_t pulses[]={100,-200,300};
  const uint8_t bytes[]={0xab,0xcd};
  for(unsigned radio=0;radio<3;++radio) {
    // All evidence types travel through exactly the same callback regardless
    // of radio. No frequency-based acceptance or implicit demodulation.
    init(c,radio,radio*3+1);
    c.raw=RxRawView::pulses(pulses,3);
    assert(dispatch_capture(c,sink)==CaptureCheck::ok);
    assert(sink.seen==&c && c.raw.pulses()==pulses);
    assert(*c.raw_metadata.evidence_kind.value()=="signed_pulses_us");
    assert(*c.raw_metadata.count_unit.value()=="pulses");
    assert(c.raw_metadata.bit_count.state()==State::not_applicable);
    assert(!c.time.duration_us.value() && !c.time.start_us.value());
    assert(!c.quality.rssi_last_dbm.value());

    init(c,radio,radio*3+2);
    c.raw=RxRawView::packed(EvidenceKind::fifo_bytes,bytes,2);
    c.raw_metadata.source_offset.set(100,State::reported,"fixture");
    c.raw_metadata.source_offset_unit.set("bytes",State::reported,"fixture");
    c.raw_metadata.trigger_offset.set(101,State::reported,"fixture");
    c.raw_metadata.trigger_offset_unit.set("bytes",State::reported,"fixture");
    c.raw_metadata.count.set(2,State::reported,"producer");
    assert(dispatch_capture(c,sink)==CaptureCheck::ok);
    assert(sink.seen==&c && c.raw.bytes()==bytes);
    assert(*c.raw_metadata.bit_count.value()==16);
    assert(c.raw_metadata.count.method()=="producer");
    assert(!c.integrity.frame_state.value());
    assert(!c.integrity.original_evidence_complete.value());

    init(c,radio,radio*3+3);
    c.raw=RxRawView::packed(EvidenceKind::demodulated_bits,bytes,2,13);
    assert(dispatch_capture(c,sink)==CaptureCheck::ok);
    assert(*c.raw_metadata.bit_count.value()==13);
  }
  assert(sink.calls==9);
  init(c,0,10);
  c.raw=RxRawView::pulses(pulses,3);
  c.identity.rx_epoch.missing(State::not_recorded,"fixture");
  assert(dispatch_capture(c,sink)==CaptureCheck::missing_identity);
  assert(!c.raw_metadata.count.value());
  init(c,0,11);
  assert(dispatch_capture(c,sink)==CaptureCheck::invalid_raw);
  c.raw=RxRawView::pulses(pulses,3);
  c.raw_metadata.count.set(4,State::reported,"fixture");
  assert(dispatch_capture(c,sink)==CaptureCheck::conflicting_raw_metadata);
  assert(*c.raw_metadata.count.value()==4 && !c.raw_metadata.evidence_kind.value());

  init(c,1,12);
  c.raw=RxRawView::pulses(pulses,3);
  c.raw_metadata.bit_count.set(3,State::estimated,"fixture");
  assert(dispatch_capture(c,sink)==CaptureCheck::conflicting_raw_metadata);
  init(c,2,13);
  c.raw=RxRawView::packed(EvidenceKind::fifo_bytes,bytes,2);
  c.raw_metadata.source_offset.set(UINT64_MAX,State::reported,"fixture");
  c.raw_metadata.source_offset_unit.set("bytes",State::reported,"fixture");
  assert(dispatch_capture(c,sink)==CaptureCheck::invalid_source_coordinates);
  c.raw_metadata.source_offset.set(100,State::reported,"fixture");
  c.raw_metadata.trigger_offset.set(102,State::reported,"fixture");
  c.raw_metadata.trigger_offset_unit.set("bytes",State::reported,"fixture");
  assert(dispatch_capture(c,sink)==CaptureCheck::invalid_source_coordinates);
  c.raw_metadata.trigger_offset.set(101,State::reported,"fixture");
  c.raw_metadata.trigger_offset_unit.set("bits",State::reported,"fixture");
  assert(dispatch_capture(c,sink)==CaptureCheck::invalid_source_coordinates);
  init(c,2,14);
  c.raw=RxRawView::packed(EvidenceKind::fifo_bytes,bytes,2);
  c.time.start_us.set(10,State::measured,"fixture");
  c.time.end_us.set(9,State::measured,"fixture");
  assert(dispatch_capture(c,sink)==CaptureCheck::invalid_time_interval);
  c.time.end_us.set(20,State::measured,"fixture");
  c.time.duration_us.set(11,State::reported,"fixture");
  assert(dispatch_capture(c,sink)==CaptureCheck::invalid_time_interval);
  assert(sink.calls==9);
  c.time.duration_us.set(10,State::reported,"fixture");
  assert(dispatch_capture(c,sink)==CaptureCheck::ok);
  assert(sink.calls==10);
  std::printf("Host ABI staging sizes: RxCapture=%zu RxHealth=%zu RxRawView=%zu bytes\n",
              sizeof(RxCapture),sizeof(RxHealth),sizeof(RxRawView));
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "fixture.cpp"
            exe = Path(tmp) / "fixture"
            src.write_text(code)
            subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-I", str(HEADER_DIR), str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
