"""Checks the built lobby archive (build\\Release\\LazySF2PatchLobby.cat) from the outside, with catx.

Run: python -I tools/test/test_lobby_cat.py   (from the repo root, after .\\build.ps1)
"""
import os
import struct
import sys
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import catx  # noqa: E402

CAT = os.path.join(ROOT, 'build', 'Release', 'LazySF2PatchLobby.cat')


def parse_str(data):
    """The stock .STR form: u32 value bytes, u32 count, 32-byte key slots, NUL-ended 8-bit values."""
    value_bytes, count = struct.unpack_from('<II', data, 0)
    assert len(data) == 8 + count * 32 + value_bytes
    keys = [data[8 + i * 32:8 + i * 32 + 32].split(b'\0')[0].decode('ascii') for i in range(count)]
    values = data[8 + count * 32:].split(b'\0')[:count]
    return dict(zip(keys, [v.decode('ascii') for v in values]))


@unittest.skipUnless(os.path.exists(CAT), 'build the mod first (.\\build.ps1)')
class BuiltLobbyCat(unittest.TestCase):
    def setUp(self):
        self.data = open(CAT, 'rb').read()
        self.files = {n: self.data[o:o + s] for n, o, s in catx.read_entries(self.data)}

    def test_holds_the_connect_screen_and_its_text(self):
        self.assertEqual(sorted(self.files), ['LazySF2PatchConnect.STR', 'NetworkConnectScreen.INI'])

    def test_lists_the_extensions_the_game_searches_for(self):
        self.assertEqual(sorted(catx.read_extensions(self.data)), ['INI', 'STR'])

    def test_ini_is_utf16_with_a_bom_and_names_its_code_and_text(self):
        raw = self.files['NetworkConnectScreen.INI']
        self.assertEqual(raw[:2], b'\xff\xfe')
        ini = raw[2:].decode('utf-16-le')
        self.assertIn('[NetworkConnectScreen]\r\n', ini)
        self.assertIn('MenuCodeDLL=..\\winmm.dll\r\n', ini)
        self.assertIn('TextFilename=LazySF2PatchConnect.str\r\n', ini)

    def test_every_text_key_of_the_ini_is_in_the_str(self):
        ini = self.files['NetworkConnectScreen.INI'][2:].decode('utf-16-le')
        rows = parse_str(self.files['LazySF2PatchConnect.STR'])
        keys = set()
        for line in ini.split('\r\n'):
            k, _, v = line.partition('=')
            if k in ('TextStringID', 'InfoTextStringID', 'DefaultTextStringID') and v:
                keys.add(v)
        global_keys = {k for k in keys if k.startswith('TXT_MENU_')}  # the game's global text table answers every stock key
        self.assertEqual(keys - global_keys, set(rows))
        self.assertTrue(all(rows.values()))
        self.assertTrue(all(k.startswith('TXT_LAZY_') for k in rows))


if __name__ == '__main__':
    unittest.main()
