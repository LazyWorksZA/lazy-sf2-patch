"""Finds real Windows user paths in the tracked text files, so that none reaches the public repo.

Placeholder names (<name>, %USERNAME%, $env:..., {user}) and the names in ALLOWED are not reported.

Run: python -I tools/test/user_paths.py   (prints file:line of each hit; exit code 1 when there is one)
"""
import os
import re
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
ALLOWED = {'pilot', 'public'}

# A drive letter (not the end of a longer word such as "https", but possibly after a \n escape) or the Git Bash form /c/.
# The name stops at the characters Windows refuses in a user name, and at quotes and brackets.
PATH = re.compile(
    r'''(?:(?:(?<![a-z])|(?<=\\[nrt]))[a-z]:[\\/]+|(?<![\w.])/c/)users[\\/]+([^\\/\s"'`<>\[\]():;|=,+*?]+)''',
    re.IGNORECASE)


def has_user_path(line):
    for m in PATH.finditer(line):
        name = m.group(1).rstrip('.')
        if name and name[0] not in '%${' and name.lower() not in ALLOWED:
            return True
    return False


def hit_lines(text):
    return [n for n, line in enumerate(text.split('\n'), 1) if has_user_path(line)]


def decode(data):
    """The text of a file's bytes, or None for a binary file."""
    if data.startswith((b'\xff\xfe', b'\xfe\xff')):
        return data.decode('utf-16', errors='replace')
    if b'\0' in data:
        return None
    return data.decode('utf-8', errors='replace')


def main():
    names = subprocess.run(['git', '-C', ROOT, 'ls-files', '-z'], capture_output=True, check=True).stdout
    hits = 0
    for name in names.decode('utf-8').split('\0'):
        file = os.path.join(ROOT, name)
        if not name or not os.path.isfile(file):
            continue
        with open(file, 'rb') as fh:
            text = decode(fh.read())
        for line in hit_lines(text) if text is not None else []:
            print('%s:%d: user path' % (name, line))
            hits += 1
    return 1 if hits else 0


if __name__ == '__main__':
    sys.exit(main())
