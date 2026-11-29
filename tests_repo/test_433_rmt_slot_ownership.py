"""Source guardrails for the dynamic RMT arena; runtime mock tests cover ownership."""
from pathlib import Path
import unittest
BASE=Path(__file__).resolve().parents[1]/"firmware/components/rflink_radio_hal"
SRC=(BASE/"rflink_rmt_rx.cpp").read_text()
HDR=(BASE/"include/rflink_rmt_rx.hpp").read_text()
RING=(BASE/"include/rflink_rmt_capture_ring.hpp").read_text()

class RmtIsrSlotOwnership(unittest.TestCase):
    def test_rearm_in_isr_not_worker(self):
        isr=SRC[SRC.index("bool IRAM_ATTR RmtPulseRx::on_rx_done("):SRC.index("esp_err_t IRAM_ATTR RmtPulseRx::arm()")]
        worker=SRC[SRC.index("void RmtPulseRx::poll_once()"):SRC.index("PulseStats RmtPulseRx::stats()")]
        self.assertIn("ring_.commit",isr)
        self.assertIn("const esp_err_t armed=self->arm()",isr)
        self.assertNotIn("sink_->",isr)
        self.assertNotIn("ESP_LOG",isr)
        self.assertNotIn("self->arm()",worker)
        self.assertLess(worker.index("ring_.peek"),worker.index("symbols_[event.index+i]"))
        self.assertLess(worker.index("symbols_[event.index+i]"),worker.index("ring_.release_front()"))
        self.assertLess(worker.index("ring_.release_front()"),worker.index("filter_short_pulses_inplace("))
    def test_no_overwrite_or_false_completion(self):
        self.assertIn("kMaxSymbols=512",HDR)
        self.assertIn("kRingSymbols=4096",HDR)
        self.assertIn("symbols_[kRingSymbols]",HDR)
        self.assertIn("if(!queued)++self->queue_drops_isr_",SRC)
        self.assertIn("candidate+MaxSymbols-oldest>ArenaSymbols",RING)
        self.assertIn("if(!w.duration0)break",SRC)
        self.assertIn("if(!w.duration1)break",SRC)
        self.assertIn("event.symbols<kMaxSymbols",SRC)
        self.assertIn("if(complete && n>=2 && sink_)",SRC)
        self.assertIn("rearm_error_isr_",SRC)
        self.assertIn("stats_.last_driver_stage=RmtRxFailureStage::rearm",SRC)

if __name__=="__main__":
    unittest.main()
