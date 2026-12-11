#!/usr/bin/env python3
"""Rebuild the TU3 Assassin's Creed Revelations MP executable image from your own files.

  python3 build_mp_image.py <GOD data dir> <tu00000003_00000000> <out dir>

<GOD data dir> is the ...\\00007000\\B5DEB48F145A4BB336C6.data folder of your disc dump
(only Data0000 and Data0015 are read). Writes to <out dir>:
  mp_base.xex      the disc's mp_scimitar_final_engine.xex (encrypted, as on disc)
  mp_base.img      its decrypted, decompressed memory image (load address 0x82000000)
  mp_tu3.img       the same image after title update 3 is applied
  mp_tu3_hdr.bin   the patched XEX header (import table, security info, page descriptors)
Hashes are checked against the known-good dump so you know the result is right.
"""
import hashlib, os, sys
from xexlib import GOD, stfs_files, xex_decompress
from xexpatch import apply_xexp

EXPECT = {
    'mp_base.xex': '2412183c281e544acca81755a8af476a370ad5f7',
    'tu_mp.xexp': '52e4544e5b9f8b2dbcf8a7874ea649ba8aa0b0fb',
}
KNOWN = {
    'mp_base.img': '7c81d35eea3bed0b17c0923908a43f63b0779222',
    'mp_tu3.img': '95ce0a0c450d49b49302fcd0590d5beba11db858',
    'mp_tu3_hdr.bin': '7965315e67f789f802e62815168461b8c585556f',
}


def check(name, data, want):
    got = hashlib.sha1(data).hexdigest()
    ok = (want is None) or got == want
    print('%-16s sha1 %s %s' % (name, got, 'OK' if ok else 'MISMATCH (expected %s)' % want))
    return ok


def main():
    god_dir, tu_path, out = sys.argv[1:4]
    os.makedirs(out, exist_ok=True)
    g = GOD(god_dir)
    ent = [f for f in g.files() if f[0] == '/mp_scimitar_final_engine.xex'][0]
    base = g.read(ent[1] * 0x800, ent[2])
    check('mp_base.xex', base, EXPECT['mp_base.xex'])
    tu = stfs_files(open(tu_path, 'rb').read())
    xexp = tu['mp_scimitar_final_engine.xexp']
    check('tu_mp.xexp', xexp, EXPECT['tu_mp.xexp'])
    img = xex_decompress(base)
    check('mp_base.img', img, KNOWN['mp_base.img'])
    hdr, img3 = apply_xexp(base, img, xexp)
    check('mp_tu3.img', img3, KNOWN['mp_tu3.img'])
    check('mp_tu3_hdr.bin', hdr, KNOWN['mp_tu3_hdr.bin'])
    for n, d in (('mp_base.xex', base), ('mp_base.img', img), ('mp_tu3.img', img3), ('mp_tu3_hdr.bin', hdr)):
        open(os.path.join(out, n), 'wb').write(d)


if __name__ == '__main__':
    main()
