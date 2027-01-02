"""Shows what a flight added to a pilot record (PilotData\\PilotNNN.plt). The game writes it when the Debrief is accepted.
Exit code 1 if the record did not change.

Run: python -I tools/test/pilot_record.py <before.plt> <after.plt>
See lazy-sf2-recon: kb/campaign.md, The pilot record.
"""
import struct
import sys

HEAD = 0x3e0
VERSION = 4
COUNTS = {'missions': 0x294, 'successes': 0x296, 'air kills': 0x2a2, 'ground kills': 0x2a4, 'buildings': 0x2a8, 'friendly kills': 0x2aa,
          'lost': 0x2a6}


def read(data):
    if len(data) < HEAD or struct.unpack_from('<i', data)[0] != VERSION:
        raise ValueError('not a pilot record of the July 2013 game')
    values = {name: struct.unpack_from('<h', data, offset)[0] for name, offset in COUNTS.items()}
    hours, minutes, seconds = struct.unpack_from('<3h', data, 0x29c)
    values['flying time (s)'] = hours * 3600 + minutes * 60 + seconds
    values['score'] = struct.unpack_from('<i', data, 0x290)[0]
    return values


def added(before, after):
    old, new = read(before), read(after)
    return {name: new[name] - old[name] for name in new}


def main(paths):
    data = []
    for path in paths:
        with open(path, 'rb') as f:
            data.append(f.read())
    change = added(*data)
    if not any(change.values()):
        print('the record did not change: the Debrief was not accepted')
        return 1
    print('pilot record: ' + ', '.join(f'{name} {value:+d}' for name, value in change.items()))
    return 0


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1:]))
