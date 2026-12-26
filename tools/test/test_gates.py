"""Tests for the text checks of gates.ps1 (user_paths.py, utf8_text.py).

Run: python -I tools/test/test_gates.py   (from the repo root; no build needed)
"""
import os
import sys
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


if __name__ == '__main__':
    unittest.main()
