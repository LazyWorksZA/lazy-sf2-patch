"""Measures how smoothly each aircraft moves in a Tacview recording (.zip.acmi or .txt.acmi).

Usage:
  python -I tools/test/acmi_jitter.py <recording>            lists the aircraft (id, type, group)
  python -I tools/test/acmi_jitter.py <recording> <id> ...   reports each aircraft's motion

For each sample triple it takes the change in velocity over time (a second difference of position) as an
acceleration. A real jet stays under about 10 g; values far above that are jumps in the drawn position (jitter or
snaps). AI jets give 0 g at the median. Compare a remote pilot's jet with the local player's and an AI wingman's.
"""
import collections
import math
import re
import sys
import zipfile


def read_acmi(path):
    if zipfile.is_zipfile(path):
        z = zipfile.ZipFile(path)
        return z.read(z.namelist()[0]).decode('utf-8-sig', errors='replace')
    with open(path, encoding='utf-8-sig', errors='replace') as fh:
        return fh.read()


def parse(text):
    t = 0.0
    props = collections.defaultdict(dict)
    track = collections.defaultdict(list)
    last = {}
    for line in text.splitlines():
        if line.startswith('#'):
            try:
                t = float(line[1:])
            except ValueError:
                pass
            continue
        if not line or line[0] in '-/' or line.startswith('0,') or ',' not in line:
            continue
        oid, rest = line.split(',', 1)
        for kv in re.split(r',(?=[A-Za-z]+=)', rest):
            if '=' not in kv:
                continue
            k, v = kv.split('=', 1)
            if k != 'T':
                props[oid][k] = v
                continue
            parts = v.split('|')
            prev = last.get(oid, [None] * len(parts))
            prev = prev + [None] * (len(parts) - len(prev))
            vals = [float(p) if p != '' else prev[i] for i, p in enumerate(parts)]
            last[oid] = vals
            if None not in vals[:3]:
                track[oid].append((t, vals[0], vals[1], vals[2]))
    return props, track


def analyse(points):
    r = 6371000.0
    xyz = [(t, math.radians(lon) * r * math.cos(math.radians(lat)), math.radians(lat) * r, alt)
           for t, lon, lat, alt in points]
    acc = []
    for a, b, c in zip(xyz, xyz[1:], xyz[2:]):
        d1, d2 = b[0] - a[0], c[0] - b[0]
        if d1 <= 0 or d2 <= 0:
            continue
        v1 = [(b[i] - a[i]) / d1 for i in (1, 2, 3)]
        v2 = [(c[i] - b[i]) / d2 for i in (1, 2, 3)]
        g = math.sqrt(sum((v2[i] - v1[i]) ** 2 for i in range(3))) / ((d1 + d2) / 2) / 9.81
        acc.append((b[0], g))
    return acc


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    props, track = parse(read_acmi(sys.argv[1]))
    air = {o: p for o, p in props.items() if 'Air' in p.get('Type', '')}
    if len(sys.argv) == 2:
        for o, p in sorted(air.items(), key=lambda x: x[1].get('Group', '')):
            print(f"{o:>8}  {p.get('Name', ''):<12} {p.get('Group', ''):<20} {p.get('Pilot', ''):<12} {len(track[o])} samples")
        return 0
    for o in sys.argv[2:]:
        acc = analyse(track.get(o, []))
        gs = sorted(g for _, g in acc)
        q = (lambda f: gs[int(f * (len(gs) - 1))]) if gs else (lambda f: 0.0)
        spikes = [(t, g) for t, g in acc if g > 15]
        per_min = collections.Counter(int(t // 60) for t, _ in spikes)
        name = air.get(o, {})
        print(f"{o} {name.get('Name', '?')} {name.get('Group', '')}: {len(track.get(o, []))} samples, "
              f"p50 {q(.5):.1f} g, p95 {q(.95):.1f} g, p99 {q(.99):.1f} g, max {gs[-1] if gs else 0:.0f} g, "
              f"{len(spikes)} jumps over 15 g")
        if spikes:
            last = int(max(t for t, _ in spikes) // 60)
            print('   jumps per minute:', [per_min.get(m, 0) for m in range(last + 1)])
    return 0


if __name__ == '__main__':
    sys.exit(main())
