"""Finds lines that are not valid UTF-8 in the tracked text files. UTF-16 files with a byte order mark are left alone.

Run: python -I tools/test/utf8_text.py   (prints file:line of each hit; exit code 1 when there is one)
"""
import os
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))


def is_utf8(data):
    try:
        data.decode('utf-8')
        return True
    except UnicodeDecodeError:
        return False


def bad_lines(data):
    if data.startswith((b'\xff\xfe', b'\xfe\xff')) or b'\0' in data or is_utf8(data):
        return []
    return [n for n, line in enumerate(data.split(b'\n'), 1) if not is_utf8(line)]


def main():
    names = subprocess.run(['git', '-C', ROOT, 'ls-files', '-z'], capture_output=True, check=True).stdout
    hits = 0
    for name in names.decode('utf-8').split('\0'):
        file = os.path.join(ROOT, name)
        if not name or not os.path.isfile(file):
            continue
        with open(file, 'rb') as fh:
            data = fh.read()
        for line in bad_lines(data):
            print('%s:%d: not valid UTF-8' % (name, line))
            hits += 1
    return 1 if hits else 0


if __name__ == '__main__':
    sys.exit(main())
