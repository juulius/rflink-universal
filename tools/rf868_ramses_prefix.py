"""Strict synchronized RAMSES prefix evidence, not a protocol verdict.

Never correct bits or concatenate captures. Report-local labels replace addresses.
"""
from collections import Counter

MANCHESTER = {v: i for i, v in enumerate(
    (0xAA,0xA9,0xA6,0xA5,0x9A,0x99,0x96,0x95,
     0x6A,0x69,0x66,0x65,0x5A,0x59,0x56,0x55))}
FLAGS = (0x0F,0x0C,0x0D,0x0B,0x27,0x24,0x25,0x23,
         0x47,0x44,0x45,0x43,0x17,0x14,0x15,0x13)
MAX_PREFIXES = 8
MAX_LOGICAL = 96


def uart_bits(value):
    return '0' + f'{value:08b}'[::-1] + '1'


SYNC = ''.join(uart_bits(v) for v in (0x33,0x55,0x53))


def scan_prefixes(cap, labels):
    bits = ''.join(f'{v:08b}' for v in bytes.fromhex(cap['hex']))
    hits = []
    limited = False
    for inverted, stream in ((False,bits),(True,bits.translate(str.maketrans('01','10')))):
        at = stream.find(SYNC)
        while at >= 0:
            if len(hits) >= MAX_PREFIXES:
                return hits, True
            nibbles = []
            reason = 'window_end'
            pos = at + len(SYNC)
            while pos+10 <= len(stream):
                word = stream[pos:pos+10]
                if word[0]!='0' or word[-1]!='1':
                    reason='uart_framing_error'
                    break
                value = int(word[1:9][::-1],2)
                if value==0x35:
                    reason='terminator'
                    break
                if value not in MANCHESTER:
                    reason='manchester_error'
                    break
                if len(nibbles)>=MAX_LOGICAL*2:
                    reason='length_limit'
                    break
                nibbles.append(MANCHESTER[value])
                pos+=10
            data = bytes((hi<<4)|lo for hi,lo in zip(nibbles[::2],nibbles[1::2]))
            hit = dict(bit_offset=at,inverted=inverted,stop_bit_offset=pos,
                       logical_prefix_bytes=len(data),stop_reason=reason,
                       dangling_nibble=bool(len(nibbles)%2),protocol_verified=False,
                       address_candidates=[])
            if data and not data[0]&0xC0:
                hdr=data[0]
                flags=FLAGS[(hdr>>2)&15]
                cursor=1
                complete=True
                for slot in range(3):
                    if flags&(1<<slot):
                        if cursor+3>len(data):
                            complete=False
                            break
                        addr=data[cursor:cursor+3]
                        cursor+=3
                        if addr not in (b'\x00\x00\x00',b'\xff\xff\xfe',b'\xff\xff\xff'):
                            label=labels.setdefault(addr,'R'+str(len(labels)+1))
                            hit['address_candidates'].append(dict(slot=slot,label=label))
                cursor+=bool(hdr&2)+bool(hdr&1)
                if complete and cursor+3<=len(data):
                    hit['command_candidate']=int.from_bytes(data[cursor:cursor+2],'big')
                    hit['declared_payload_bytes']=data[cursor+2]
                    expected=cursor+3+data[cursor+2]+1
                    hit['expected_logical_bytes']=expected
                    hit['checksum_candidate_valid']=(reason=='terminator' and not len(nibbles)%2
                        and len(data)==expected and sum(data)%256==0)
            hits.append(hit)
            at=stream.find(SYNC,at+1)
    return hits, limited


def analyze_prefixes(captures, outputs):
    labels, counts, seen = {}, Counter(), set()
    for cap,out in zip(captures,outputs):
        if cap['format'] not in ('clocked_bits_hex','carrier_bits_hex'):
            continue
        if cap['capture_id'] in seen:
            counts['duplicate_rows_ignored']+=1
            continue
        seen.add(cap['capture_id'])
        counts['windows_scanned']+=1
        hits,limited=scan_prefixes(cap,labels)
        if limited:
            counts['window_prefix_limit_reached']+=1
        if hits:
            counts['windows_with_sync']+=1
            counts['prefixes']+=len(hits)
            out['ramses_prefix_evidence']=hits
            for hit in hits:
                counts[hit['stop_reason']]+=1
                if hit['address_candidates']:
                    counts['prefixes_with_address']+=1
                if 'command_candidate' in hit:
                    counts['prefixes_with_command']+=1
    counts['anonymous_address_candidates']=len(labels)
    return dict(version=1,summary=dict(counts),notes=[
        'Exact UART-framed sync and Manchester prefix evidence only, including both polarities.',
        'Report-local address labels are not verified devices; no raw addresses or payload exported.',
        'Checksum candidate is not a native decoder verdict. Never join independent captures or repair bits.',
        'At most eight prefixes per window; offsets are relative to the original bit window.'])
