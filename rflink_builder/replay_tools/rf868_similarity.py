"""Bounded offline comparison of shifted 868 MHz bit windows; no decoding."""
from collections import Counter

SEED = 48
MAX_WINDOWS = 128
MAX_BITS = 4096
MAX_SEEDS_PER_PAIR = 32
MAX_MATCHES = 40
INVERT = str.maketrans('01', '10')


def informative(bits):
    n = len(bits)
    if n < SEED:
        return False
    ones = bits.count('1')
    transitions = sum(a != b for a, b in zip(bits, bits[1:]))
    return (n * .2 <= ones <= n * .8 and n * .2 <= transitions <= n * .85
            and len({bits[i:i+8] for i in range(0, n-7, 8)}) >= 4)


def seed_index(bits):
    # Ignore repeated seeds within one window (ambiguous alignment).
    index = {}
    for i in range(len(bits)-SEED+1):
        seed = bits[i:i+SEED]
        if seed in index:
            index[seed] = -1
        elif informative(seed):
            index[seed] = i
    return {seed: i for seed, i in index.items() if i >= 0}


def time_relation(a, b):
    if a.get('boot_id') is None or a.get('boot_id') != b.get('boot_id'):
        return 'unknown', None
    try:
        gap = abs(int(a['uptime_ms']) - int(b['uptime_ms']))
    except (KeyError, TypeError, ValueError):
        return 'unknown', None
    # Conservative: close observations may describe one on-air event.
    # Uptime timestamps are observation timestamps, not RF frame boundaries.
    return ('nearby_possible_overlap' if gap <= 100 else 'separated_observations'), gap


def same_fifo_extent(a, b):
    """Known shared coordinates imply possible duplicate source bytes."""
    boot_a, boot_b = a.get('boot_id'), b.get('boot_id')
    if (type(boot_a) not in (int, str) or type(boot_b) not in (int, str)
            or not str(boot_a).strip() or str(boot_a).strip() != str(boot_b).strip()
            or a['stream_epoch'] != b['stream_epoch']):
        return False
    start_a, start_b = a['stream_offset'], b['stream_offset']
    return max(start_a, start_b) < min(start_a + a['count'], start_b + b['count'])


def compare_windows(captures, *, fifo=False):
    windows, seen, counts = [], set(), Counter()
    formats = ('fifo_stream_hex',) if fifo else ('carrier_bits_hex', 'clocked_bits_hex')
    for cap in captures:
        if cap.get('format') not in formats or cap.get('radio') != 2:
            continue
        ident = (cap['capture_id'], cap['stream_epoch'], cap['stream_offset'],
                 cap['trigger_offset'], cap['incomplete']) if fifo else cap['capture_id']
        if ident in seen:
            counts['duplicate_rows_ignored'] += 1
            continue
        seen.add(ident)
        counts['unique_windows'] += 1
        raw = bytes.fromhex(cap['hex'])
        n = cap.get('bit_count', len(raw)*8)
        if not isinstance(n, int) or not SEED <= n <= min(MAX_BITS, len(raw)*8):
            counts['skipped_length'] += 1
            continue
        if len(windows) >= MAX_WINDOWS:
            counts['skipped_window_limit'] += 1
            continue
        bits = ''.join(f'{b:08b}' for b in raw)[:n]
        index = seed_index(bits)
        windows.append((cap, bits, index,
                        {seed.translate(INVERT): pos for seed, pos in index.items()} if fifo else {}))
    counts['compared_windows'] = len(windows)
    matches = []
    for i, (a, x, ix, _) in enumerate(windows):
        for b, y, iy, inv_iy in windows[i+1:]:
            if a['frequency_hz'] != b['frequency_hz']:
                continue
            if fifo and same_fifo_extent(a, b):
                counts['pairs_skipped_shared_offsets'] += 1
                continue
            counts['pairs_checked'] += 1
            # Same-polarity and inverted seeds are both bounded by the same
            # extension budget. Never compare the same source offsets as
            # independent repetition evidence.
            common = [(ix[s], iy[s], False) for s in ix.keys() & iy.keys()]
            if fifo:
                common.extend((ix[s], inv_iy[s], True) for s in ix.keys() & inv_iy.keys())
            if not common:
                continue
            covered = []
            best = None
            for p, q, inverted in sorted(common):
                if any(lo <= p and p+SEED <= hi and q-p == delta and inv == inverted
                       for lo, hi, delta, inv in covered):
                    continue
                if len(covered) >= MAX_SEEDS_PER_PAIR:
                    counts['pairs_seed_limited'] += 1
                    break
                lo, hi = p, p+SEED
                delta = q-p
                while lo > 0 and lo+delta > 0 and (x[lo-1] != y[lo+delta-1]) == inverted:
                    lo -= 1
                while hi < len(x) and hi+delta < len(y) and (x[hi] != y[hi+delta]) == inverted:
                    hi += 1
                covered.append((lo, hi, delta, inverted))
                if informative(x[lo:hi]) and (best is None or hi-lo > best['matched_bits']):
                    relation, gap = time_relation(a, b)
                    best = {'capture_a':a['capture_id'], 'capture_b':b['capture_id'],
                            'offset_a':lo, 'offset_b':lo+delta, 'matched_bits':hi-lo,
                            'format_a':a['format'], 'format_b':b['format'],
                            'time_relation':relation, 'gap_ms':gap,
                            'protocol_verified':False}
                    if fifo:
                        best['polarity'] = 'inverted' if inverted else 'same'
            if best:
                counts['matching_pairs'] += 1
                if fifo:
                    counts[best['polarity']+'_polarity_pairs'] += 1
                counts[best['time_relation']+'_pairs'] += 1
                matches.append(best)
    matches.sort(key=lambda m:(-m['matched_bits'],m['capture_a'],m['capture_b']))
    counts['reported_pairs'] = min(len(matches), MAX_MATCHES)
    counts['longest_match_bits'] = max((m['matched_bits'] for m in matches), default=0)
    return {'version':1,'summary':dict(counts),'matches':matches[:MAX_MATCHES],
            'limits':{'seed_bits':SEED,'max_windows':MAX_WINDOWS,'max_bits':MAX_BITS,
                      'max_seeds_per_pair':MAX_SEEDS_PER_PAIR,'max_reported_pairs':MAX_MATCHES},
            'notes':(['FIFO single-device exports only; same-boot/epoch overlapping offset pairs excluded.',
                      'Same or inverted exact substrings; no stitching, frame or device identification.'] if fifo else []) +
                    ['Exact substrings only; low-complexity and ambiguous seeds excluded.',
                     'Offsets are positions in captured windows, not protocol fields.',
                     'Nearby observations within 100 ms may overlap; separate timestamps do not prove separate transmissions.',
                     'No raw bits exported. Bounded search may miss matches; no match is not proof of different devices.']}
