"""Tests for tools/release_notes.ps1.

Run: python -I tools/test/test_release_notes.py   (needs pwsh)
"""
import os
import subprocess
import tempfile
import unittest

SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'release_notes.ps1')
HEAD = '# Changelog\n\nAll changes.\n\n'


class ReleaseNotes(unittest.TestCase):
    def notes(self, key, changelog):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, 'CHANGELOG.md')
            with open(path, 'w', encoding='utf-8', newline='') as f:
                f.write(changelog)
            r = subprocess.run(['pwsh', '-NoProfile', '-File', SCRIPT, '-Key', key, '-Changelog', path], stdin=subprocess.DEVNULL,
                               capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=60)
        return r.returncode, r.stdout + r.stderr

    def refused(self, reason, key, changelog):
        code, said = self.notes(key, changelog)
        self.assertEqual(code, 1, said)
        self.assertIn(reason, said)

    def test_gives_the_section_of_the_whole_version(self):
        text = HEAD + '## Unreleased\n\n## 1.3.0-alpha\n\n### Fixed\n\n- an alpha fix\n\n## 1.3.0 (2027-02-01)\n\n- the final\n\n## 1.2.0\n\n- old\n'
        for newline in ('\n', '\r\n'):
            for key, want in (('1.3.0-alpha', '### Fixed\n\n- an alpha fix'), ('1.3.0', '- the final'), ('1.2.0', '- old')):
                with self.subTest(key=key, newline=newline):
                    code, said = self.notes(key, text.replace('\n', newline))
                    self.assertEqual((code, said.replace('\r\n', '\n').strip()), (0, want))

    def test_refuses_entries_under_unreleased(self):
        for newline in ('\n', '\r\n'):
            with self.subTest(newline=newline):
                text = HEAD + '## Unreleased\n\n- forgotten\n\n## 1.3.0-alpha\n\n- a fix\n'
                self.refused('Unreleased still has entries', '1.3.0-alpha', text.replace('\n', newline))

    def test_a_paragraph_is_an_entry_too(self):
        self.refused('Unreleased still has entries', '1.3.0', HEAD + '## Unreleased\n\n**Protocol version 29.**\n\n## 1.3.0\n\n- a fix\n')

    def test_refuses_a_missing_heading(self):
        self.refused('no entries under "## 1.3.0"', '1.3.0', HEAD + '## Unreleased\n\n## 1.3.0-alpha\n\n- a fix\n')

    def test_refuses_an_empty_section(self):
        self.refused('no entries under "## 1.3.0"', '1.3.0', HEAD + '## Unreleased\n\n## 1.3.0\n\n## 1.2.0\n\n- old\n')

    def test_refuses_a_section_with_subheadings_only(self):
        self.refused('no entries under "## 1.3.0"', '1.3.0', HEAD + '## Unreleased\n\n## 1.3.0\n\n### Fixed\n\n## 1.2.0\n\n- old\n')

    def test_finds_entries_under_any_unreleased_heading(self):
        for second in ('## Unreleased', '## unreleased'):
            with self.subTest(second):
                self.refused('Unreleased still has entries', '1.3.0', HEAD + f'## Unreleased\n\n## 1.3.0\n\n- a fix\n\n{second}\n\n- forgotten\n')

    def test_refuses_a_heading_that_is_there_twice(self):
        self.refused('more than one "## 1.3.0"', '1.3.0', HEAD + '## 1.3.0\n\n- a fix\n\n## 1.3.0\n\n- another\n')

    def test_an_empty_subheading_under_unreleased_is_no_entry(self):
        code, said = self.notes('1.3.0', HEAD + '## Unreleased\n\n### Fixed\n\n## 1.3.0\n\n- a fix\n')
        self.assertEqual((code, said.strip()), (0, '- a fix'))


if __name__ == '__main__':
    unittest.main()
