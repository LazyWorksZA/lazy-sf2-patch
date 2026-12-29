"""Closes a ticket and lists every line of an open milestone's description that names it.

  python tools/close_ticket.py 57 --comment status.md

--comment posts the file as the closing comment first; leave it out if the status comment is already there. The labels
stay. The milestones are not changed: remove or update the listed lines yourself (docs/agents/issue-tracker.md).
"""
import argparse
import json
import re
import subprocess
import sys

REPO = 'LazyWorksZA/lazy-sf2-recon'


def lines_naming(milestones, ticket):
    """(milestone number, title, line number, line) of each line with #<ticket> or a link to it."""
    name = re.compile(rf'(?:#|/issues/){ticket}(?!\d)')
    return [(m['number'], m['title'], i, line)
            for m in milestones
            for i, line in enumerate((m['description'] or '').splitlines(), 1) if name.search(line)]


def close(ticket, comment, gh, say):
    """gh(*args) runs the GitHub CLI and gives its output; it raises if that fails."""
    milestones = json.loads(gh('api', f'repos/{REPO}/milestones?state=open&per_page=100'))  # first: a failure changes nothing
    if comment:
        gh('issue', 'comment', str(ticket), '-R', REPO, '--body-file', comment)
    gh('issue', 'close', str(ticket), '-R', REPO)
    say(f'closed #{ticket}')
    found = lines_naming(milestones, ticket)
    say('these milestone lines name it:' if found else 'no open milestone names it')
    last = None
    for number, title, i, line in found:
        if number != last:
            say(f'milestone {number}, {title}')
            last = number
        say(f'  line {i}: {line}')


def run_gh(*args):
    r = subprocess.run(['gh', *args], capture_output=True, encoding='utf-8')
    if r.returncode:
        raise SystemExit(f'gh {args[0]} {args[1]} failed: {r.stderr.strip()}')
    return r.stdout


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('ticket', type=int)
    p.add_argument('--comment', help='a file with the closing comment')
    a = p.parse_args()
    sys.stdout.reconfigure(encoding='utf-8')
    close(a.ticket, a.comment, run_gh, print)


if __name__ == '__main__':
    main()
