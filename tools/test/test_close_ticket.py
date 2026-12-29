"""Tests for tools/close_ticket.py, with made-up milestones and no GitHub.

Run: python -I tools/test/test_close_ticket.py
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import close_ticket  # noqa: E402

URL = 'https://github.com/LazyWorksZA/lazy-sf2-recon/issues/'


def milestone(number, title, description):
    return {'number': number, 'title': title, 'description': description}


class LinesNaming(unittest.TestCase):
    def test_every_milestone_and_line(self):
        found = close_ticket.lines_naming([
            milestone(2, 'Second', f'Intro\r\n- [#57]({URL}57): tests\r\n- [#9]({URL}9): wheels'),
            milestone(3, 'Third', f'## Notes\n\n- [#57]({URL}57) before [#54]({URL}54).\nDone after [#57]({URL}57)')], 57)
        self.assertEqual(found, [
            (2, 'Second', 2, f'- [#57]({URL}57): tests'),
            (3, 'Third', 3, f'- [#57]({URL}57) before [#54]({URL}54).'),
            (3, 'Third', 4, f'Done after [#57]({URL}57)')])

    def test_a_bare_number(self):
        self.assertEqual(len(close_ticket.lines_naming([milestone(1, 'M', 'waits for #57')], 57)), 1)

    def test_longer_numbers_are_other_tickets(self):
        text = f'#570 #157 [x]({URL}571) [y]({URL}157)'
        self.assertEqual(close_ticket.lines_naming([milestone(1, 'M', text)], 57), [])

    def test_no_description(self):
        self.assertEqual(close_ticket.lines_naming([milestone(1, 'M', None)], 57), [])


class Close(unittest.TestCase):
    def run_close(self, comment, fail=None):
        calls, said = [], []

        def gh(*args):
            calls.append(args)
            if fail and args[:len(fail)] == fail:
                raise SystemExit('gh failed')
            return '[{"number": 2, "title": "Second", "description": "- #57 tests"}]' if args[0] == 'api' else ''

        try:
            close_ticket.close(57, comment, gh, said.append)
        except SystemExit:
            said.append('stopped')
        return [c[:2] for c in calls if c[0] == 'issue'], said

    def test_comments_before_it_closes(self):
        calls, said = self.run_close('status.md')
        self.assertEqual(calls, [('issue', 'comment'), ('issue', 'close')])
        self.assertIn('  line 1: - #57 tests', said)

    def test_without_a_comment_file(self):
        self.assertEqual(self.run_close(None)[0], [('issue', 'close')])

    def test_stays_open_if_the_comment_fails(self):
        self.assertEqual(self.run_close('status.md', ('issue', 'comment')), ([('issue', 'comment')], ['stopped']))

    def test_nothing_changes_if_the_milestones_cannot_be_read(self):
        self.assertEqual(self.run_close('status.md', ('api',)), ([], ['stopped']))


if __name__ == '__main__':
    unittest.main()
