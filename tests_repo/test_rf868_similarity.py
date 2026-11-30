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

    def test_fifo_shift_and_inverted_polarity(self):
        def fifo(seq, value, offset, time, epoch=1, boot=1):
            return _parse_capture(dict(radio=2, format='fifo_stream_hex',
                frequency_hz=868300000, boot_id=boot, sequence=seq,
                uptime_ms=time, stream_epoch=epoch, stream_offset=offset,
                trigger_offset=offset, incomplete=False,
                hex=bytes(int(value[i:i+8],2) for i in range(0,len(value),8)).hex()))
        shared = bits(144, 33)
        a = fifo(1, bits(81,1)+shared+bits(31,2), 100, 1000)
        b = fifo(2, bits(42,3)+shared+bits(70,4), 500, 1400)
        c = fifo(3, bits(42,3)+shared+bits(70,4), 110, 1100)
        d = fifo(4, (bits(42,3)+shared+bits(70,4)).translate(sim.INVERT), 900, 2000)
        report = make_report([a,b,c,d],{},[],structural_only=True)
        result = report['fifo_stream_similarity']
        self.assertEqual(report['rf868_similarity']['summary']['compared_windows'], 0)
        self.assertEqual(result['summary']['pairs_skipped_shared_offsets'], 1)
        self.assertEqual(result['summary']['pairs_checked'], 5)
        matches = {(m['capture_a'],m['capture_b']):m for m in result['matches']}
        ab = matches[a['capture_id'],b['capture_id']]
        self.assertGreaterEqual(ab['matched_bits'], 144)
        self.assertEqual(ab['offset_b']-ab['offset_a'], -39)
        self.assertEqual(ab['polarity'], 'same')
        ad = matches[a['capture_id'],d['capture_id']]
        self.assertEqual(ad['polarity'], 'inverted')
        self.assertGreaterEqual(ad['matched_bits'], 144)
        self.assertFalse(ad['protocol_verified'])
        self.assertNotIn((a['capture_id'],c['capture_id']), matches)
        self.assertNotIn(shared,json.dumps(result))
        other_epoch = fifo(5, bits(42,3)+shared+bits(70,4), 110, 2200, epoch=2)
        self.assertEqual(sim.compare_windows([a,other_epoch],fifo=True)['summary']['pairs_checked'],1)
        unknown_boot = fifo(6, bits(42,3)+shared+bits(70,4), 110, 2400, boot=None)
        result = sim.compare_windows([a,unknown_boot],fifo=True)
        self.assertEqual(result['matches'][0]['time_relation'],'unknown')
        with patch.object(sim,'MAX_WINDOWS',1):
            self.assertEqual(sim.compare_windows([a,b],fifo=True)['summary']['skipped_window_limit'],1)

    def test_mirror(self):
        self.assertEqual((ROOT/'tools/rf868_similarity.py').read_bytes(),
            (ROOT/'rflink_builder/replay_tools/rf868_similarity.py').read_bytes())


if __name__=='__main__':
    unittest.main()
