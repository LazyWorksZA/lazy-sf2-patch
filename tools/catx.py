"""List or extract entries from a ThirdWire .cat archive (SF2, July 2013 format).

Format (all little-endian; see lazy-sf2-recon: option-trace.md):
  0x00  wchar[4]  L"CAT\\0"
  0x08  u32       version (4)
  0x0c  u32       entry count
  0x10  u32 x7    0x10 = extension count (the game needs the list after the entry table); the rest unused (see lazy-sf2-recon: cat-format-recon.md)
  0x2c  entries:  u32 offset, u32 size, u32 name_bytes, wchar name[name_bytes/2] (NUL-terminated)
Entry data is stored uncompressed at the absolute file offset.

Usage:
  python tools/catx.py list    <file.cat> [substring]
  python tools/catx.py extract <file.cat> <out_dir> [substring]
  python tools/catx.py pack    <in_dir> <file.cat>     (our own files only: plain, unprotected; with the extension list the game needs; files must be non-empty)

Extracted game data must stay outside the repository (EULA 3(d)).
"""
import os
import struct
import sys

HEADER_SIZE = 0x2c


def read_entries(data):
    if data[:8] != 'CAT\0'.encode('utf-16-le'):
        raise ValueError('not a CAT archive')
    version, count = struct.unpack_from('<II', data, 8)
    if version != 4:
        raise ValueError(f'unsupported CAT version {version}')
    pos, entries = HEADER_SIZE, []
    for _ in range(count):
        offset, size, name_bytes = struct.unpack_from('<III', data, pos)
        pos += 12
        name = data[pos:pos + name_bytes].decode('utf-16-le').rstrip('\0')
        pos += name_bytes
        if offset + size > len(data):
            raise ValueError(f'entry {name} runs past end of file')
        entries.append((name, offset, size))
    return entries


def _table_end(data):
    count = struct.unpack_from('<I', data, 0xc)[0]
    pos = HEADER_SIZE
    for _ in range(count):
        name_bytes = struct.unpack_from('<I', data, pos + 8)[0]
        pos += 12 + name_bytes
    return pos


def read_extensions(data):
    """The extension list that follows the entry table (header 0x10 = its count)."""
    pos, out = _table_end(data), []
    for _ in range(struct.unpack_from('<I', data, 0x10)[0]):
        n = struct.unpack_from('<I', data, pos)[0]
        out.append(data[pos + 4:pos + 4 + n].decode('utf-16-le').rstrip('\0'))
        pos += 4 + n
    return out


def extension_list_end(data):
    pos = _table_end(data)
    for _ in range(struct.unpack_from('<I', data, 0x10)[0]):
        pos += 4 + struct.unpack_from('<I', data, pos)[0]
    return pos


def pack(in_dir, cat_path):
    """Writes every file directly in `in_dir` into a plain .cat the game can search.

    See lazy-sf2-recon: cat-format-recon.md. The game finds a name only if its extension is in the list written after
    the entry table, and rejects entries of size 0.
    """
    names = sorted(n for n in os.listdir(in_dir) if os.path.isfile(os.path.join(in_dir, n)))
    blobs = [open(os.path.join(in_dir, n), 'rb').read() for n in names]
    if not names or any(not b for b in blobs):
        raise ValueError('a cat needs at least one file, and every file must be non-empty')
    encoded = [(n + '\0').encode('utf-16-le') for n in names]
    exts = sorted({n.rsplit('.', 1)[1].upper() for n in names if '.' in n})
    ext_encoded = [(e + '\0').encode('utf-16-le') for e in exts]
    table = sum(12 + len(e) for e in encoded) + sum(4 + len(e) for e in ext_encoded)
    out = bytearray('CAT\0'.encode('utf-16-le'))
    # 0x14 and 0x28 hold, in stock cats, about the total data size and a constant 35 (no effect found); 0x18..0x24 are unused.
    fields = bytearray(HEADER_SIZE - len(out) - 8)
    struct.pack_into('<I', fields, 0x10 - 0x10, len(exts))
    struct.pack_into('<I', fields, 0x14 - 0x10, sum(len(b) for b in blobs))
    struct.pack_into('<I', fields, 0x28 - 0x10, 35)
    out += struct.pack('<II', 4, len(names)) + fields
    offset = HEADER_SIZE + table
    for e, b in zip(encoded, blobs):
        out += struct.pack('<III', offset, len(b), len(e)) + e
        offset += len(b)
    for e in ext_encoded:
        out += struct.pack('<I', len(e)) + e
    for b in blobs:
        out += b
    with open(cat_path, 'wb') as f:
        f.write(out)


def main(argv):
    if len(argv) == 4 and argv[1] == 'pack':
        pack(argv[2], argv[3])
        print(f'packed {argv[2]} into {argv[3]}')
        return
    if len(argv) < 3 or argv[1] not in ('list', 'extract'):
        sys.exit(__doc__)
    data = open(argv[2], 'rb').read()
    entries = read_entries(data)
    if argv[1] == 'list':
        needle = argv[3].upper() if len(argv) > 3 else ''
        for name, offset, size in entries:
            if needle in name.upper():
                print(f'{offset:10d} {size:10d}  {name}')
        return
    if len(argv) < 4:
        sys.exit(__doc__)
    out_dir, needle = argv[3], (argv[4].upper() if len(argv) > 4 else '')
    root = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
    if os.path.abspath(out_dir).startswith(root):
        sys.exit('refusing to extract game data into the repository')
    os.makedirs(out_dir, exist_ok=True)
    n = 0
    for name, offset, size in entries:
        if needle in name.upper():
            safe = os.path.basename(name.replace('\\', '/'))
            with open(os.path.join(out_dir, safe), 'wb') as f:
                f.write(data[offset:offset + size])
            n += 1
    print(f'extracted {n} entries to {out_dir}')


if __name__ == '__main__':
    main(sys.argv)
