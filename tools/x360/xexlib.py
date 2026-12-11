"""Shared helpers: XEX2 headers, AES, LZX (via liblzxwin), GOD and STFS readers.

Everything here reads files the user already owns (their disc dump and title update).
Nothing from the game is stored in this repository.
"""
import ctypes, os, struct, sys
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

RETAIL_KEY = bytes.fromhex('20B185A59D28FDC340583FBB0896BF91')
HERE = os.path.dirname(os.path.abspath(__file__))
_lzx = None


def lzx_lib():
    global _lzx
    if _lzx is None:
        path = os.environ.get('LZXWIN', os.path.join(HERE, 'liblzxwin.so'))
        _lzx = ctypes.CDLL(path)
    return _lzx


def lzx(src, dlen, window_bits, window=None):
    """LZX-decompress src to dlen bytes; window preloads the dictionary (XEX delta)."""
    s = ctypes.create_string_buffer(bytes(src), len(src))
    o = ctypes.create_string_buffer(dlen)
    w = ctypes.create_string_buffer(bytes(window), len(window)) if window is not None else None
    r = lzx_lib().lzx_win(s, ctypes.c_size_t(len(src)), o, ctypes.c_size_t(dlen), window_bits,
                          w, ctypes.c_size_t(len(window) if window is not None else 0))
    if r:
        raise RuntimeError('lzx error %d' % r)
    return o.raw


def aes_ecb_dec(k, d):
    c = Cipher(algorithms.AES(k), modes.ECB()).decryptor(); return c.update(d) + c.finalize()


def aes_cbc_dec(k, d):
    c = Cipher(algorithms.AES(k), modes.CBC(b'\0' * 16)).decryptor(); return c.update(d) + c.finalize()


def xex_headers(d):
    """Returns (header_size, security_offset, {opt_header_key: value})."""
    _, _, hs, _, so, cnt = struct.unpack('>4sIIIII', d[:24])
    H = {}
    for i in range(cnt):
        k, v = struct.unpack('>II', d[24 + i * 8:32 + i * 8]); H[k] = v
    return hs, so, H


def xex_decompress(d):
    """Decrypt + LZX-decompress a retail base XEX. Returns the memory image."""
    hs, so, H = xex_headers(d)
    img_size, = struct.unpack('>I', d[so + 4:so + 8])
    sk = aes_ecb_dec(RETAIL_KEY, d[so + 0x150:so + 0x160])
    o = H[0x3FF]
    _, enc, comp = struct.unpack('>IHH', d[o:o + 8])
    if comp != 2:
        raise ValueError('only LZX-compressed base XEX supported (comp=%d)' % comp)
    win, bsz = struct.unpack('>II', d[o + 8:o + 16])
    body = d[hs:]; body = body[:len(body) // 16 * 16]
    p = aes_cbc_dec(sk, body) if enc == 1 else body
    cat = bytearray(); pos = 0; size = bsz
    while size:
        blk = p[pos:pos + size]
        nsize, = struct.unpack('>I', blk[:4]); q = 24
        while True:
            cs, = struct.unpack('>H', blk[q:q + 2]); q += 2
            if cs == 0: break
            cat += blk[q:q + cs]; q += cs
        pos += size; size = nsize
    return lzx(bytes(cat), img_size, win.bit_length() - 1)


# ---- Games on Demand container (dumped disc) ----
BPF = 0xCB * 0xCC


class GOD:
    def __init__(s, datadir):
        s.dir = datadir; s.fh = {}

    def blk(s, n):
        f = n // BPF; r = n % BPF; g = r // 0xCC; i = r % 0xCC
        off = 0x1000 + g * (0x1000 + 0xCC * 0x1000) + 0x1000 + i * 0x1000
        if f not in s.fh:
            s.fh[f] = open(os.path.join(s.dir, 'Data%04d' % f), 'rb')
        s.fh[f].seek(off); return s.fh[f].read(0x1000)

    def read(s, addr, n):
        out = b''
        while n > 0:
            b = addr // 0x1000; o = addr % 0x1000; c = min(n, 0x1000 - o)
            out += s.blk(b)[o:o + c]; addr += c; n -= c
        return out

    def files(s):
        vd = s.read(32 * 0x800, 0x800)
        assert vd[:20] == b'MICROSOFT*XBOX*MEDIA'
        rs, rsz = struct.unpack('<II', vd[0x14:0x1c])
        return gdf_walk(s, rs, rsz)


def gdf_walk(g, sec, size, path='', out=None):
    if out is None: out = []
    d = g.read(sec * 0x800, size)

    def ent(off, seen):
        if off * 4 >= len(d) or off in seen: return
        seen.add(off); p = off * 4
        l, r, st, sz, at, nl = struct.unpack('<HHIIBB', d[p:p + 14])
        if l == 0xFFFF: return
        name = d[p + 14:p + 14 + nl].decode('latin1')
        if l: ent(l, seen)
        full = path + '/' + name
        if at & 0x10:
            out.append((full, st, sz, True)); gdf_walk(g, st, sz, full, out)
        else:
            out.append((full, st, sz, False))
        if r: ent(r, seen)
    ent(0, set()); return out


# ---- STFS (title update package) ----
def stfs_files(d):
    hs, = struct.unpack('>I', d[0x340:0x344]); fht = (hs + 0xFFF) & ~0xFFF
    vd = d[0x379:0x379 + 0x24]; sex = (~vd[2]) & 1
    ftc, = struct.unpack('<H', vd[3:5]); ftb = int.from_bytes(vd[5:8], 'little')

    def bn(b):
        r = (((b + 0xAA) // 0xAA) << sex) + b
        if b < 0xAA: return r
        if b < 0x70E4: return r + (((b + 0x70E4) // 0x70E4) << sex)
        return (1 << sex) + r + (((b + 0x70E4) // 0x70E4) << sex)
    addr = lambda b: (bn(b) << 12) + fht
    ft = b''.join(d[addr(ftb + i):addr(ftb + i) + 0x1000] for i in range(ftc))
    out = {}
    for i in range(0, len(ft), 0x40):
        e = ft[i:i + 0x40]; nl = e[0x28] & 0x3F
        if not nl: continue
        name = e[:nl].decode('latin1'); flags = e[0x28]
        nb = int.from_bytes(e[0x29:0x2C], 'little'); sb = int.from_bytes(e[0x2F:0x32], 'little')
        size, = struct.unpack('>I', e[0x34:0x38])
        if flags & 0x80: continue
        if not flags & 0x40:
            raise NotImplementedError('non-contiguous STFS file ' + name)
        out[name] = b''.join(d[addr(sb + k):addr(sb + k) + 0x1000] for k in range(nb))[:size]
    return out
