"""Tests for gates.ps1: its text checks (user_paths.py, utf8_text.py) and the temp folder it gives the tool tests.

Run: python -I tools/test/test_gates.py   (from the repo root; no build needed)
"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import user_paths  # noqa: E402
import utf8_text  # noqa: E402

# Built from parts, so that the scan of the tracked files does not report this file.
DRIVE = 'C' + ':'
BS = '\\'


def path(sep, name, root=DRIVE):
    return root + sep + 'Users' + sep + name + sep + 'x.txt'


class UserPaths(unittest.TestCase):
    def test_a_backslash_path_is_a_hit(self):
        self.assertTrue(user_paths.has_user_path('log: ' + path(BS, 'jdoe')))

    def test_double_backslashes_are_a_hit(self):
        self.assertTrue(user_paths.has_user_path('L"' + path(BS * 2, 'jdoe') + '"'))

    def test_forward_slashes_are_a_hit(self):
        self.assertTrue(user_paths.has_user_path(path('/', 'jdoe')))

    def test_a_git_bash_path_is_a_hit(self):
        self.assertTrue(user_paths.has_user_path(path('/', 'jdoe', root='/c')))

    def test_case_does_not_matter(self):
        self.assertTrue(user_paths.has_user_path(path(BS, 'JDoe').lower()))
        self.assertTrue(user_paths.has_user_path(path(BS, 'jdoe').upper()))

    def test_a_path_that_ends_at_the_name_is_a_hit(self):
        self.assertTrue(user_paths.has_user_path('home is ' + DRIVE + BS + 'Users' + BS + 'jdoe.'))

    def test_a_path_after_an_escape_is_a_hit(self):
        self.assertTrue(user_paths.has_user_path(BS + 'n' + path(BS * 2, 'jdoe')))

    def test_allowed_names_are_not_hits(self):
        for name in ('Pilot', 'Public', 'public', '<name>', '<user>', '%USERNAME%', '$env:USERNAME', '$USER', '{user}', '...'):
            for sep in (BS, BS * 2, '/'):
                self.assertFalse(user_paths.has_user_path(path(sep, name)), name)

    def test_a_name_that_only_starts_with_an_allowed_name_is_a_hit(self):
        self.assertTrue(user_paths.has_user_path(path(BS, 'Pilot2')))

    def test_a_pattern_or_a_url_is_not_a_hit(self):
        self.assertFalse(user_paths.has_user_path('^c:' + BS * 2 + 'users' + BS * 2 + '[^' + BS * 2 + ']+'))
        self.assertFalse(user_paths.has_user_path('https://users/jdoe'))

    def test_hits_give_the_line_numbers(self):
        self.assertEqual(user_paths.hit_lines('a\r\n' + path(BS, 'jdoe') + '\r\nb\r\n' + path('/', 'ann')), [2, 4])

    def test_utf16_is_read_and_binary_is_skipped(self):
        text = path(BS, 'jdoe')
        self.assertEqual(user_paths.decode(text.encode('utf-16')), text)
        self.assertIsNone(user_paths.decode(b'MZ\0\0' + text.encode()))


class Utf8Text(unittest.TestCase):
    def test_a_windows_byte_is_a_hit_on_its_line(self):
        self.assertEqual(utf8_text.bad_lines(b'a\r\nrecon \xa742.1\r\nb\r\n\xe9'), [2, 4])

    def test_utf8_and_ascii_are_not_hits(self):
        self.assertEqual(utf8_text.bad_lines(b'plain\nrecon \xc2\xa742.1\n'), [])

    def test_utf16_and_binary_are_skipped(self):
        self.assertEqual(utf8_text.bad_lines('recon \u00a742.1'.encode('utf-16')), [])
        self.assertEqual(utf8_text.bad_lines(b'MZ\0\0\xa7'), [])


class TempFolder(unittest.TestCase):
    def seen_by(self, check, code, *options):
        """The lines that code writes to seen.txt as the check of that name of the real gates.ps1. The other checks are missing."""
        with tempfile.TemporaryDirectory() as repo:
            tools = os.path.join(repo, 'tools', 'test')
            os.makedirs(tools)
            os.makedirs(os.path.join(repo, 'build', 'Release'))
            shutil.copy(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'gates.ps1'), tools)
            with open(os.path.join(tools, check), 'w') as f:
                f.write(code)
            subprocess.run(['pwsh', '-NoProfile', '-File', os.path.join(tools, 'gates.ps1'), *options],
                           stdin=subprocess.DEVNULL, capture_output=True, timeout=100)
            with open(os.path.join(repo, 'seen.txt'), encoding='utf-8') as f:
                return f.read().splitlines()

    def test_the_tool_tests_get_a_long_temp_folder_under_another_name(self):
        temp, real, tmp = self.seen_by('user_paths.py', "import os; t = os.environ['TEMP']; open('seen.txt', 'w', encoding='utf-8')"
                                       ".write('\\n'.join([t, os.path.realpath(t), os.environ['TMP']]))", '-SkipSlow')
        self.assertEqual(temp, tmp)
        self.assertGreater(len(real), len(os.path.realpath(tempfile.gettempdir())) + 60)
        self.assertNotEqual(temp.lower(), real.lower())
        self.assertFalse(os.path.exists(real), 'the folder is removed')

    def test_the_later_checks_get_the_normal_temp_folder(self):
        seen = self.seen_by('netdll-undefined.ps1', 'Set-Content seen.txt $env:TEMP, $env:TMP')
        self.assertEqual(seen, [os.environ['TEMP'], os.environ['TMP']])


if __name__ == '__main__':
    unittest.main()
