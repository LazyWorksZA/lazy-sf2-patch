"""Round-trip test for `catx.py pack`: pack a folder, read it back with catx, compare bytes.

Run: python -I tools/test/test_catx_pack.py   (from the repo root)
"""
import os
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
sys.path.insert(0, TOOLS)
import catx  # noqa: E402


class PackRoundTrip(unittest.TestCase):
    def test_empty_file_is_refused(self):
        # The game rejects the whole archive when an entry has a zero size.
        with tempfile.TemporaryDirectory() as tmp:
            src = os.path.join(tmp, 'src')
            os.makedirs(src)
            open(os.path.join(src, 'e.ini'), 'wb').close()
            with self.assertRaises(ValueError):
                catx.pack(src, os.path.join(tmp, 'o.cat'))

    def test_pack_then_read_and_extract(self):
        files = {'A.INI': b'[A]\r\nx=1\r\n', 'Second.txt': bytes(range(256)) * 3, 'b.ini': b'x'}
        with tempfile.TemporaryDirectory() as tmp:
            src = os.path.join(tmp, 'src')
            os.makedirs(src)
            for name, data in files.items():
                with open(os.path.join(src, name), 'wb') as f:
                    f.write(data)
            cat = os.path.join(tmp, 'out.cat')
            catx.pack(src, cat)
            data = open(cat, 'rb').read()
            entries = catx.read_entries(data)
            # Header fields seen in the same way in stock cats (values only, no game bytes): 0x14 = total entry data size, 0x28 = 35.
            self.assertEqual(struct.unpack_from('<I', data, 0x14)[0], sum(len(c) for c in files.values()))
            self.assertEqual(struct.unpack_from('<I', data, 0x28)[0], 35)
            self.assertEqual(sorted(e[0] for e in entries), sorted(files))
            for name, offset, size in entries:
                self.assertEqual(data[offset:offset + size], files[name])
            # The game's extension prefilter needs the list: u32 count at 0x10, then u32 byte length + UTF-16 name
            # (no dot, upper case, NUL included), right after the entry table. Without it nothing is ever found.
            self.assertEqual(struct.unpack_from('<I', data, 0x10)[0], 2)
            self.assertEqual(catx.read_extensions(data), ['INI', 'TXT'])
            self.assertEqual(min(e[1] for e in entries), catx.extension_list_end(data))
            out = os.path.join(tmp, 'extracted')
            result = subprocess.run([sys.executable, '-I', os.path.join(TOOLS, 'catx.py'), 'extract', cat, out],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            for name, content in files.items():
                self.assertEqual(open(os.path.join(out, name), 'rb').read(), content)


if __name__ == '__main__':
    unittest.main()
