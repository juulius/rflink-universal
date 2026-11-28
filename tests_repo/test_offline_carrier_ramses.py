"""Native carrier scanning and separate unverified RAMSES prefix evidence."""
import json
import sys
import unittest
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools'))
import rf_replay
from rf868_ramses_prefix import MANCHESTER, uart_bits, scan_prefixes

def fixture(damaged=False, offset=1980, inverted=False):
    logical=bytes.fromhex('18 12 34 56 12 34 56 31 D9 03 00 00 04')
    logical+=bytes([-sum(logical)%256])
    encode={v:k for k,v in MANCHESTER.items()}
    wire=[0x33,0x55,0x53]
    for v in logical:
        wire.extend((encode[v>>4],encode[v&15]))
    wire.append(0x35)
    if damaged:
        wire[13]=0x01
    bits='0'*offset+''.join(map(uart_bits,wire))
    bits+='0'*((-len(bits))%8)
    if inverted:
        bits=bits.translate(str.maketrans('01','10'))
    raw=bytes(int(bits[i:i+8],2) for i in range(0,len(bits),8))
    return rf_replay._parse_capture(dict(radio=2,format='carrier_bits_hex',
        capture_phase='sync868_carrier_window',boot_id=1,sequence=1,
        uptime_ms=1000,hex=raw.hex(),bit_count=len(bits)))

class CarrierRamsesTests(unittest.TestCase):
    def test_native_valid_frame_crosses_block_boundary(self):
        for inverted in (False,True):
            report=rf_replay.make_report([fixture(inverted=inverted)],{},[])
            row=report['results'][0]
            self.assertEqual(row['result']['reason'],'sync_ramses_checksum_valid')
            self.assertEqual(row['result']['protocol'],'ramses_ii')
            hit=row['ramses_prefix_evidence'][0]
            self.assertEqual(hit['command_candidate'],0x31D9)
            self.assertTrue(hit['checksum_candidate_valid'])
            self.assertFalse(hit['protocol_verified'])
            self.assertNotIn('123456',json.dumps(report).lower())
    def test_partial_is_not_native_verdict(self):
        report=rf_replay.make_report([fixture(damaged=True)],{},[])
        row=report['results'][0]
        self.assertIsNone(row['result']['protocol'])
        hit=row['ramses_prefix_evidence'][0]
        self.assertEqual(hit['stop_reason'],'manchester_error')
        self.assertEqual(hit['address_candidates'][0]['label'],'R1')
        self.assertFalse(hit['protocol_verified'])
    def test_no_sync_no_prefix(self):
        c=fixture()
        c['hex']='AA'*len(bytes.fromhex(c['hex']))
        self.assertEqual(scan_prefixes(c,{})[0],[])
    def test_mirror(self):
        name='rf868_ramses_prefix.py'
        self.assertEqual((ROOT/'tools'/name).read_bytes(),(ROOT/'rflink_builder/replay_tools'/name).read_bytes())
