"""Summarise TOTK_ZA_TRACE_JSONL files (runtime/frame_rate.c) into one table, optionally with pass/fail checks.

    python tools/za_timing_summary.py run1.jsonl run2.jsonl ... [--skip 10] [--check]

Per file: present rate, ns_per_s of the time channels (the game's step per real second, 1e9 when it keeps up with the
clock), world clock against wall, the share of seconds with a present rate under 90% of the median, and the world clock
events. With --check the exit code is 1 when the world channel's ns_per_s or the world/wall ratio leaves 1.00 +-1% on
average (a single run is noisy: judge the mean of three), or when the trace has a bad channel/index.
"""
import argparse
import json
import statistics
import sys


def load(path):
    rows = [json.loads(l) for l in open(path, encoding='utf-8') if l.strip()]
    return [r for r in rows if r['type'] == 'sec'], [r for r in rows if r['type'] == 'world']


def summarise(path, skip=10):
    sec, events = load(path)
    sec = sec[skip:]
    if not sec:
        return None
    win = [(r['t1_ns'] - r['t0_ns']) / 1e9 for r in sec]
    rate = [r['presents'] / w for r, w in zip(sec, win)]
    # The channel's ns per real second: the steps the host wrote (exact; the table value sampled at the end of a second
    # is not the average of that second) times the channel's calls per present.
    ch = [r['step_written_ns_sum'] / w * max((c['calls_per_present'] for c in r['channels'] if c['idx'] == 0), default=0)
          for r, w in zip(sec, win)]
    live = [(r, w) for r, w in zip(sec, win) if r['world_us'] >= 0 and r['world_us_delta'] > 0]
    ratio = sum(r['world_us_delta'] for r, _ in live) / 1e6 / sum(w for _, w in live) if live else None
    med = statistics.median(rate)
    return {
        'file': path,
        'seconds': len(sec),
        'present_hz': statistics.mean(rate),
        'ns_per_s': statistics.mean(c for c in ch if c) if any(ch) else 0,
        'world_wall': ratio,
        'dip_share': sum(1 for x in rate if x < 0.9 * med) / len(rate),
        'bad': max(r['bad'] for r in sec),
        'events': [e['event'] for e in events],
    }


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('files', nargs='+')
    ap.add_argument('--skip', type=int, default=10, help='seconds to leave out at the start (title, loading)')
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args(argv)
    fail = False
    print(f'{"file":40} {"sec":>4} {"present_hz":>10} {"ns_per_s":>10} {"world/wall":>10} {"dips":>6}  events')
    for f in a.files:
        s = summarise(f, a.skip)
        if not s:
            print(f'{f}: no data')
            fail = True
            continue
        w = s['world_wall']
        print(f'{f[-40:]:40} {s["seconds"]:4d} {s["present_hz"]:10.1f} {s["ns_per_s"] / 1e9:10.3f} '
              f'{(f"{w:.3f}" if w is not None else "-"):>10} {s["dip_share"]:6.1%}  {",".join(s["events"])}')
        if a.check:
            if s['bad']:
                print('  FAIL: bad channel/index in the trace (the W20/W22 reading is wrong)')
                fail = True
            if abs(s['ns_per_s'] / 1e9 - 1) > 0.01:
                print('  FAIL: channel ns_per_s outside 1.00 +-1%')
                fail = True
            if w is None or abs(w - 1) > 0.01:
                print('  FAIL: world/wall outside 1.00 +-1% (or the clock never started)')
                fail = True
    return 1 if fail else 0


if __name__ == '__main__':
    sys.exit(main())
