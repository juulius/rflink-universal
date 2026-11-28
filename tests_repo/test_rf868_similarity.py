"""Offline shifted-window evidence: alignment, privacy, overlap, bounds."""
import json
import random
import sys
import unittest
from pathlib import Path
from unittest.mock import patch
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/'tools'))
import rf868_similarity as sim
from rf_replay import make_report, _parse_capture


def bits(n, seed):
    rng = random.Random(seed)
    return ''.join(str(rng.randrange(2)) for _ in range(n))


def capture(seq, value, time, fmt='carrier_bits_hex'):
    return _parse_capture(dict(radio=2, format=fmt, frequency_hz=868300000,
        capture_phase='sync868_carrier_window' if fmt=='carrier_bits_hex' else 'sync868_preamble_window',
        boot_id=1, sequence=seq, uptime_ms=time, bit_count=len(value),
        hex=bytes(int(value[i:i+8],2) for i in range(0,len(value),8)).hex()))


class SimilarityTests(unittest.TestCase):
    def test_shifted_match_and_report(self):
        shared = bits(144, 33)
        a = capture(1,bits(80,1)+shared+bits(32,2),1000)
        b = capture(2,bits(40,3)+shared+bits(72,4),1410)
        result = make_report([a,b,a],{},[],structural_only=True)['rf868_similarity']
        self.assertEqual(result['summary']['pairs_checked'],1)
        self.assertEqual(result['summary']['duplicate_rows_ignored'],1)
        self.assertEqual(result['summary']['separated_observations_pairs'],1)
        match = result['matches'][0]
        self.assertGreaterEqual(match['matched_bits'],144)
        self.assertEqual(match['offset_b']-match['offset_a'],-40)
        self.assertEqual(match['gap_ms'],410)
        self.assertFalse(match['protocol_verified'])
        self.assertNotIn(shared,json.dumps(result))

    def test_possible_overlap(self):
        a = capture(1,bits(504,5),1000,'clocked_bits_hex')
        b = capture(2,bits(80,6)+bits(504,5)+bits(80,7),950)
        result = sim.compare_windows([a,b])
        self.assertEqual(result['summary']['nearby_possible_overlap_pairs'],1)
        self.assertEqual(result['matches'][0]['matched_bits'],504)

    def test_low_complexity_rejected(self):
        for data in ('1'*256,'01'*128,'00110101'*32):
            self.assertEqual(sim.compare_windows([capture(1,data,1000),
                capture(2,data,2000)])['matches'],[])

    def test_bounded_windows(self):
        with patch.object(sim,'MAX_WINDOWS',1):
            result=sim.compare_windows([capture(1,bits(256,1),1000),
                capture(2,bits(256,2),2000)])
        self.assertEqual(result['summary']['skipped_window_limit'],1)

    def test_mirror(self):
        self.assertEqual((ROOT/'tools/rf868_similarity.py').read_bytes(),
            (ROOT/'rflink_builder/replay_tools/rf868_similarity.py').read_bytes())


if __name__=='__main__':
    unittest.main()
