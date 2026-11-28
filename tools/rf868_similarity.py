"""Bounded offline comparison of shifted 868 MHz bit windows; no decoding."""
from collections import Counter

SEED = 48
MAX_WINDOWS = 128
MAX_BITS = 4096
MAX_SEEDS_PER_PAIR = 32
MAX_MATCHES = 40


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


def compare_windows(captures):
    windows, seen, counts = [], set(), Counter()
    for cap in captures:
        if cap.get('format') not in ('carrier_bits_hex', 'clocked_bits_hex') or cap.get('radio') != 2:
            continue
        ident = cap['capture_id']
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
        windows.append((cap, bits, seed_index(bits)))
    counts['compared_windows'] = len(windows)
    matches = []
    for i, (a, x, ix) in enumerate(windows):
        for b, y, iy in windows[i+1:]:
            if a['frequency_hz'] != b['frequency_hz']:
                continue
            counts['pairs_checked'] += 1
            common = ix.keys() & iy.keys()
            if not common:
                continue
            covered = []
            best = None
            for seed in sorted(common, key=lambda s: (ix[s], iy[s])):
                p, q = ix[seed], iy[seed]
                if any(lo <= p and p+SEED <= hi and q-p == delta for lo, hi, delta in covered):
                    continue
                if len(covered) >= MAX_SEEDS_PER_PAIR:
                    counts['pairs_seed_limited'] += 1
                    break
                lo, hi = p, p+SEED
                delta = q-p
                while lo > 0 and lo+delta > 0 and x[lo-1] == y[lo+delta-1]:
                    lo -= 1
                while hi < len(x) and hi+delta < len(y) and x[hi] == y[hi+delta]:
                    hi += 1
                covered.append((lo, hi, delta))
                if informative(x[lo:hi]) and (best is None or hi-lo > best['matched_bits']):
                    relation, gap = time_relation(a, b)
                    best = {'capture_a':a['capture_id'], 'capture_b':b['capture_id'],
                            'offset_a':lo, 'offset_b':lo+delta, 'matched_bits':hi-lo,
                            'format_a':a['format'], 'format_b':b['format'],
                            'time_relation':relation, 'gap_ms':gap,
                            'protocol_verified':False}
            if best:
                counts['matching_pairs'] += 1
                counts[best['time_relation']+'_pairs'] += 1
                matches.append(best)
    matches.sort(key=lambda m:(-m['matched_bits'],m['capture_a'],m['capture_b']))
    counts['reported_pairs'] = min(len(matches), MAX_MATCHES)
    counts['longest_match_bits'] = max((m['matched_bits'] for m in matches), default=0)
    return {'version':1,'summary':dict(counts),'matches':matches[:MAX_MATCHES],
            'limits':{'seed_bits':SEED,'max_windows':MAX_WINDOWS,'max_bits':MAX_BITS,
                      'max_seeds_per_pair':MAX_SEEDS_PER_PAIR,'max_reported_pairs':MAX_MATCHES},
            'notes':['Exact same-polarity substrings only; low-complexity and ambiguous seeds excluded.',
                     'Offsets are positions in captured windows, not protocol fields.',
                     'Nearby observations within 100 ms may overlap; separate timestamps do not prove separate transmissions.',
                     'No raw bits exported. Bounded search may miss matches; no match is not proof of different devices.']}
