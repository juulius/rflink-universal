"""Offline FIFO diagnostics: synthetic data only, no protocol claims."""
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import rf_replay as replay


def cap(offset, data, epoch=1, boot="2", incomplete=False, sequence=None):
    return replay._parse_capture({
        "radio": 2, "format": "fifo_stream_hex", "hex": data,
        "stream_epoch": epoch, "stream_offset": offset,
        "trigger_offset": offset, "incomplete": incomplete,
        "boot_id": boot, "sequence": sequence if sequence is not None else offset,
    })


class FifoOfflineIntegrityTests(unittest.TestCase):
    def analyze(self, caps):
        outputs = replay.replay(caps, structural_only=True)
        result = replay.analyze_fifo_stream_evidence(caps, outputs)
        self.assertFalse(result["protocol_verified"])
        self.assertTrue(all(not row["result"]["protocol_verified"] for row in outputs))
        return result["summary"], outputs

    def test_exact_and_conflicting_overlap_in_offset_order(self):
        a = cap(10, "00 FF AA 55")
        b = cap(12, "AA 55 01")
        c = cap(14, "02 03")
        counts, rows = self.analyze([c, a, b])
        self.assertEqual(counts["matching_overlap_pairs"], 1)
        self.assertEqual(counts["conflicting_overlap_pairs"], 1)
        self.assertEqual(counts["matching_overlap_bytes"], 2)
        self.assertEqual(counts["conflicting_overlap_bytes"], 1)
        self.assertEqual(rows[0]["fifo_stream_evidence"]["previous_window_relation"], "conflict")
        self.assertEqual(rows[2]["fifo_stream_evidence"]["overlap_bytes"], 2)
        self.assertEqual(rows[1]["fifo_stream_evidence"]["bit_count"], 32)
        self.assertEqual(rows[1]["fifo_stream_evidence"]["ones"], 16)
        self.assertEqual(counts["ff_bytes"], 1)
        self.assertEqual(counts["zero_bytes"], 1)

    def test_boot_epoch_separation_and_missing_provenance(self):
        counts, rows = self.analyze([
            cap(10, "AA BB"), cap(10, "11 22", epoch=2),
            cap(10, "33 44", boot="3"), cap(10, "55 66", boot=None),
            cap(11, "77 88", boot=None),
        ])
        self.assertEqual(counts["adjacent_pairs"], 0)
        self.assertEqual(counts["missing_boot_windows"], 2)
        self.assertEqual(counts["unique_windows"], 5)

    def test_duplicate_rows_gaps_and_incomplete_windows(self):
        a = cap(0, "FF FF")
        b = cap(2, "00")
        c = cap(10, "55", incomplete=True)
        counts, rows = self.analyze([a, a, b, c])
        self.assertEqual(counts["windows"], 4)
        self.assertEqual(counts["unique_windows"], 3)
        self.assertEqual(counts["duplicate_rows_ignored"], 1)
        self.assertEqual(counts["retained_bytes"], 4)
        self.assertEqual(counts["incomplete_windows"], 1)
        self.assertEqual(counts["unretained_gap_pairs"], 1)
        self.assertEqual(rows[2]["fifo_stream_evidence"]["previous_window_relation"], "adjacent")
        self.assertEqual(rows[3]["fifo_stream_evidence"]["previous_window_relation"], "unretained_gap")
        self.assertEqual(rows[0]["fifo_stream_evidence"]["longest_constant_run"], 16)

    def test_report_and_legacy_separation(self):
        report = replay.make_report([cap(0, "AA 55")], {}, [], structural_only=True)
        self.assertEqual(report["fifo_stream_insights"]["summary"]["windows"], 1)
        self.assertEqual(report["rf868_insights"]["summary"].get("windows", 0), 0)
        self.assertEqual(report["results"][0]["result"]["reason"], "fifo_stream_window_observation_only")
        self.assertNotIn("hex", report["results"][0])
        self.assertEqual((ROOT/"tools/rf_replay.py").read_bytes(),
                         (ROOT/"rflink_builder/replay_tools/rf_replay.py").read_bytes())
