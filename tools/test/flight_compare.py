"""Pictures and sound of a botflight.ps1 run. Times are seconds after the bot's Welcome.

  sheet   <out folder> <runs> <png> [--box L,T,R,B] [--at 8,12,17]   the same crop of each run at the given times, one row per run
  onoff   <out folder> <runs> <png> [--box ...] [--every 10 --on 5]  mean picture with the bot's switch on, off, and the difference
  sound   <out folder> <runs> [--every 10 --on 5]                    the frequencies that are louder with the switch on
  rounds  <out folder> <runs> [--every 10 --on 5]                    gun rounds of each shooter with the switch on and off, from the
                                                                     Tacview recordings in <out folder>/tacview (they hold
                                                                     tracers only: a gun without them shows no rounds)
  aim     <out folder> <runs> --target "RAMROD 12"                   how far each shooter's rounds miss: degrees right/up of the target
                                                                     when they are as far out as it is, the median per second of firing.
                                                                     *: the recording has no round of that second that got so far, so
                                                                     this is at the rounds' last place and holds the lead and the drop.
                                                                     Right means little when the target is overhead
  record  <wav> <seconds>                                            records what the PC plays (botflight.ps1 calls it)

<runs> is a comma-separated list of run names. The switch is on from 10, 20, ... s, for --on seconds, as with lazysf2-bot
--radar-mode. sheet names the object in view and the last key of botflight.ps1 -Keys. The box is in pixels of the -small.png shots. Needs Pillow and numpy; record needs soundcard.
"""
import argparse
import bisect
import collections
import datetime
import glob
import math
import os
import re
import statistics
import sys
import wave

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from acmi_jitter import read_acmi  # noqa: E402


def clock(text):
    return datetime.datetime.strptime(text, '%H:%M:%S.%f')


def welcome_time(folder, run):
    with open(f'{folder}/lazysf2-{run}.log', encoding='utf-8', errors='replace') as fh:
        return clock(re.search(r'(\S+) \[.*welcomed into', fh.read())[1])


def shot_lines(folder):
    with open(f'{folder}/shots.txt', encoding='utf-8') as fh:
        return [line.split() for line in fh]


def shots(folder, run):
    """(name, seconds after the Welcome) of each numbered shot of a run."""
    start = welcome_time(folder, run)
    return [(s[0], (clock(s[1]) - start).total_seconds()) for s in shot_lines(folder) if re.fullmatch(re.escape(run) + r'-\d+', s[0])]


def label_at(folder, run, seconds):
    """What a run's view showed at that moment (the mod logs it when LAZYSF2_PROBE_DIR is set), and the last key pressed before."""
    start = welcome_time(folder, run)
    with open(f'{folder}/lazysf2-{run}.log', encoding='utf-8', errors='replace') as fh:
        views = [((clock(at) - start).total_seconds(), what) for at, what in re.findall(r'^(\S+) \[.*?\] view: shows (.+?)\s*$', fh.read(), re.M)]
    keys = [((clock(s[2]) - start).total_seconds(), s[3]) for s in shot_lines(folder) if s[:2] == ['key', run]]
    view = [what for t, what in views if t <= seconds][-1:]
    key = [f'{k} {seconds - t:.1f} s before' for t, k in keys if t <= seconds][-1:]
    return ', '.join(view + key)


def phase(t, every, on, margin=0.8):
    """'on', 'off', or None near a change of the switch and before its first time on."""
    if t < every:
        return None
    p = t % every
    if margin < p < on - margin:
        return 'on'
    return 'off' if on + margin < p < every - margin else None


def crop(folder, name, box):
    from PIL import Image
    return Image.open(f'{folder}/{name}-small.png').convert('RGB').crop(box)


def sheet(a):
    from PIL import Image, ImageDraw
    w, h = a.box[2] - a.box[0], a.box[3] - a.box[1] + 16
    runs = a.runs.split(',')
    out = Image.new('RGB', (w * len(a.at), h * len(runs)))
    draw = ImageDraw.Draw(out)
    for y, run in enumerate(runs):
        have = shots(a.folder, run)
        for x, want in enumerate(a.at):
            name, t = min(have, key=lambda s: abs(s[1] - want))
            out.paste(crop(a.folder, name, a.box), (x * w, y * h + 16))
            draw.text((x * w + 4, y * h + 2), f'{name} t={t:.1f}s {label_at(a.folder, run, t)}', fill='white')
    out.save(a.png)
    print(a.png, out.size)


def onoff(a):
    import numpy as np
    from PIL import Image
    rows = []
    for run in a.runs.split(','):
        seen = {'on': [], 'off': []}
        for name, t in shots(a.folder, run):
            p = phase(t, a.every, a.on)
            if p:
                seen[p].append(np.asarray(crop(a.folder, name, a.box), float))
        on, off = np.mean(seen['on'], 0), np.mean(seen['off'], 0)
        diff = np.abs(on - off)
        print(f"{run}: {len(seen['on'])} shots on, {len(seen['off'])} off, largest difference {diff.max():.0f}")
        rows.append(np.hstack([on, off, np.clip(diff * 4, 0, 255)]))
    Image.fromarray(np.vstack(rows).astype('uint8')).save(a.png)


def sound(a):
    import numpy as np
    n = 8192
    for run in a.runs.split(','):
        began = next(clock(s[2]) for s in shot_lines(a.folder) if s[:2] == ['audio', run])
        lag = (began - welcome_time(a.folder, run)).total_seconds() + 0.8   # the recorder needs about 0.8 s to start
        with wave.open(f'{a.folder}/{run}.wav') as f:
            rate = f.getframerate()
            x = np.frombuffer(f.readframes(f.getnframes()), '<i2') / 32768
        level = float(np.sqrt((x ** 2).mean()))
        if level == 0:
            print(f'{run}: silent')
            continue
        spectra = {'on': [], 'off': []}
        for i in range(0, len(x) - n, n // 2):
            p = phase(lag + (i + n / 2) / rate, a.every, a.on)
            if p:
                spectra[p].append(np.abs(np.fft.rfft(x[i:i + n] * np.hanning(n))))
        on, off = np.median(spectra['on'], 0), np.median(spectra['off'], 0)
        gain = 20 * np.log10((on + 1e-3) / (off + 1e-3))
        top = ', '.join(f'{i * rate / n:.0f} Hz {gain[i]:+.0f} dB' for i in np.argsort(-gain)[:6])
        print(f'{run}: level {level:.3f}; louder with the switch on: {top}')


def recording(folder, run):
    """The text of the run's recording, and how many seconds after the Welcome it starts."""
    # A recording belongs to the run with the nearest Welcome: a run without one must not take its neighbour's.
    logs = glob.glob(glob.escape(folder) + '/lazysf2-*.log')
    welcomes = {}
    for name in (os.path.basename(p)[len('lazysf2-'):-len('.log')] for p in logs):
        try:
            welcomes[name] = welcome_time(folder, name)
        except TypeError:   # a failed flight, without a Welcome
            pass
    welcome, found = welcome_time(folder, run), []
    for path in glob.glob(glob.escape(folder) + '/tacview/*.acmi'):
        text = read_acmi(path)
        start = datetime.datetime.strptime(re.search(r'ReferenceTime=([^,\n]*)Z', text)[1] + '+0000', '%Y-%m-%dT%H:%M:%S%z')
        local = clock(start.astimezone().strftime('%H:%M:%S.%f'))
        if min(welcomes, key=lambda r: abs((local - welcomes[r]).total_seconds())) == run:
            found.append(((local - welcome).total_seconds(), text))
    lag, text = min(found, key=lambda f: abs(f[0]), default=(None, None))
    if lag is None or abs(lag) > 120:
        raise SystemExit(f'{run}: no Tacview recording that starts near its Welcome')
    return text, lag


def rounds(a):
    for run in a.runs.split(','):
        text, t = recording(a.folder, run)
        begin, names, fired = t, {}, collections.defaultdict(list)
        for line in text.splitlines():
            if line.startswith('#'):
                t = begin + float(line[1:])
                continue
            oid = line.split(',', 1)[0]
            prop = dict(p.split('=', 1) for p in line.split(',') if '=' in p)
            if 'Name' in prop:
                names[oid] = f"{prop['Name']} {prop.get('Pilot', '')}".strip()
            if prop.get('Type') == 'Projectile+Bullet':
                fired[prop.get('Parent')].append(t)
        if not fired:
            print(f'{run}: no rounds')
        for shooter, times in fired.items():
            # The recording gives its start in whole seconds, so times can be 1 s off. Before its first time on the switch is off too.
            margin = 1.3
            n = collections.Counter('off' if t < a.every - margin else phase(t, a.every, a.on, margin) for t in times)
            seconds = ' '.join(f'{s}:{k}' for s, k in sorted(collections.Counter(int(t // 1) for t in times).items()))
            print(f"{run}: {names.get(shooter, 'unknown shooter')}: {n['on']} on, {n['off']} off, {n[None]} near a change; "
                  f'by second: {seconds}')


def direction(a, b):
    """Heading and elevation from a to b, in degrees."""
    east, north, up = (q - p for p, q in zip(a, b))
    return math.degrees(math.atan2(east, north)), math.degrees(math.atan2(up, math.hypot(east, north)))


def tracks(text, lag):
    """Each object's name, and its (time, (east, north, up)) samples; and the shooter of each round."""
    t, names, track, shooter = lag, {}, collections.defaultdict(list), {}
    for line in text.splitlines():
        if line.startswith('#'):
            t = lag + float(line[1:])
            continue
        oid = line.split(',', 1)[0]
        prop = dict(p.split('=', 1) for p in line.split(',') if '=' in p)
        if 'Name' in prop:
            names[oid] = f"{prop['Name']} {prop.get('Pilot', '')}".strip()
        if prop.get('Type') == 'Projectile+Bullet':
            shooter[oid] = prop.get('Parent')
        values = prop.get('T', '').split('|')
        if len(values) < 5:
            continue
        # lon|lat|alt|u|v, or lon|lat|alt|roll|pitch|yaw|u|v|heading; an empty one has not changed
        fresh = [values[3], values[4], values[2]] if len(values) == 5 else [values[6], values[7], values[2]]
        old = track[oid][-1][1] if track[oid] else (0.0, 0.0, 0.0)
        track[oid].append((t, tuple(float(v) if v else o for v, o in zip(fresh, old))))
    return names, track, shooter


def place(track, t):
    i = bisect.bisect_right(track, t, key=lambda s: s[0])
    if i in (0, len(track)):
        return track[min(i, len(track) - 1)][1]
    (t0, a), (t1, b) = track[i - 1], track[i]
    return tuple(p + (q - p) * (t - t0) / (t1 - t0) for p, q in zip(a, b))


def passing(shot, target):
    """When and where a round is as far from its gun as the target is then, and True; or its last sample, and False."""
    start = shot[0][1]
    gap = [math.dist(start, place(target, t)) - math.dist(start, p) for t, p in shot]
    for i in range(1, len(shot)):
        if gap[i] <= 0:
            t = shot[i - 1][0] + (shot[i][0] - shot[i - 1][0]) * gap[i - 1] / (gap[i - 1] - gap[i])
            return t, place(shot, t), True
    # A round that hits is gone before that: its next step would have taken it there.
    arrived = len(shot) > 2 and gap[-1] <= math.dist(shot[-2][1], shot[-1][1])
    return shot[-1][0], shot[-1][1], arrived


def aim(a):
    for run in a.runs.split(','):
        names, track, shooter = tracks(*recording(a.folder, run))
        found = [oid for oid, name in names.items() if track[oid] and (name == a.target or name.endswith(' ' + a.target))]
        if len(found) != 1:
            raise SystemExit(f"{run}: {len(found) or 'no'} object{'s' if found else ''} named '{a.target}'")
        target = track[found[0]]
        off = collections.defaultdict(lambda: collections.defaultdict(list))
        for oid, by in shooter.items():
            (t0, start), (t1, then) = (track[oid] + [(0, None)])[:2]
            if then is None or t1 <= t0 or then == start:
                continue
            t, there, arrived = passing(track[oid], target)
            flown, wanted = direction(start, there), direction(start, place(target, t))
            off[by][int(t0 // 1)].append((arrived, (flown[0] - wanted[0] + 180) % 360 - 180, flown[1] - wanted[1]))
        if not off:
            print(f'{run}: no rounds')
        for by, seconds in off.items():
            row = []
            for s in sorted(seconds):
                arrived = [r for r in seconds[s] if r[0]]
                right, up = (round(statistics.median(v)) for v in list(zip(*(arrived or seconds[s])))[1:])
                row.append(f"{s}:{right:+d}/{up:+d}{'' if arrived else '*'}")
            print(f"{run}: {names.get(by, 'unknown shooter')} at {names[found[0]]}: {' '.join(row)}")


def record(a):
    import numpy as np
    import soundcard
    rate = 22050
    loop = soundcard.get_microphone(str(soundcard.default_speaker().id), include_loopback=True)
    with loop.recorder(samplerate=rate, channels=1) as r, wave.open(a.wav, 'wb') as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        for _ in range(a.seconds):
            w.writeframes((np.clip(r.record(numframes=rate)[:, 0], -1, 1) * 32767).astype('<i2').tobytes())


def numbers(kind):
    return lambda text: tuple(kind(v) for v in text.split(','))


def main(args=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(required=True)
    for name, fn in (('sheet', sheet), ('onoff', onoff), ('sound', sound), ('rounds', rounds), ('aim', aim)):
        s = sub.add_parser(name)
        s.set_defaults(fn=fn)
        s.add_argument('folder')
        s.add_argument('runs')
        if fn not in (sound, rounds, aim):
            s.add_argument('png')
            s.add_argument('--box', type=numbers(int), default=(0, 0, 1280, 720))
        if fn is sheet:
            s.add_argument('--at', type=numbers(float), default=(8, 12, 17, 22, 27, 32, 42, 52))
        elif fn is aim:
            s.add_argument('--target', required=True, help='the name, or the pilot, of one object in the recording')
        else:
            s.add_argument('--every', type=float, default=10)
            s.add_argument('--on', type=float, default=5)
    s = sub.add_parser('record')
    s.set_defaults(fn=record)
    s.add_argument('wav')
    s.add_argument('seconds', type=int)
    a = p.parse_args(args)
    a.fn(a)


if __name__ == '__main__':
    main()
