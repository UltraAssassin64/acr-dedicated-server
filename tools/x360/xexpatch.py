"""Apply an Xbox 360 XEXP delta (title update) to a base XEX.

Port of the algorithm in Xenia's XexModule::ApplyPatch / lzxdelta_apply_patch (BSD-3).
"""
import hashlib, struct
from xexlib import RETAIL_KEY, aes_ecb_dec, aes_cbc_dec, lzx, xex_headers


def _apply_delta(buf, data, wb):
    q = n = 0
    while q + 12 <= len(data):
        old, new, ul, cl = struct.unpack('>IIHH', data[q:q + 12])
        if not (old or new or ul or cl): break
        if cl == 0:
            buf[new:new + ul] = b'\0' * ul
        elif cl == 1:
            buf[new:new + ul] = bytes(buf[old:old + ul])
        else:
            buf[new:new + ul] = lzx(data[q + 12:q + 12 + cl], ul, wb, bytes(buf[old:old + ul]))
        q += 12 + (cl if cl > 1 else 0); n += 1
    return n


def apply_xexp(base_xex, base_image, xexp, log=print):
    """Returns (patched_header_bytes, patched_image_bytes)."""
    bhs, bso, _ = xex_headers(base_xex)
    phs, pso, PH = xex_headers(xexp)
    ff = PH[0x3FF]
    _, enc, comp, win = struct.unpack('>IHHI', xexp[ff:ff + 12])
    if comp != 3:
        raise ValueError('not a delta patch (comp=%d)' % comp)
    wb = win.bit_length() - 1
    bs = struct.unpack('>I', xexp[ff + 12:ff + 16])[0]; bh = xexp[ff + 16:ff + 36]
    dp = PH[0x5FF]
    size, tver, sver = struct.unpack('>III', xexp[dp:dp + 12])
    ikey = xexp[dp + 0x20:dp + 0x30]
    sth, hso, hss, hto, iso, iss, ito = struct.unpack('>7I', xexp[dp + 0x30:dp + 0x4C])
    orig_sk = aes_ecb_dec(RETAIL_KEY, base_xex[bso + 0x150:bso + 0x160])

    H = bytearray(base_xex[:bhs]); tgt = sth or hto + hss
    if len(H) < tgt: H += b'\0' * (tgt - len(H))
    if hso: H[hto:hto + hss] = H[hso:hso + hss]
    _apply_delta(H, xexp[dp + 0x4C:dp + size], wb)
    H = H[:tgt]
    _, nso, _ = xex_headers(bytes(H))
    new_sk = aes_ecb_dec(RETAIL_KEY, bytes(H[nso + 0x150:nso + 0x160]))
    new_isz = struct.unpack('>I', H[nso + 4:nso + 8])[0]
    if aes_ecb_dec(new_sk, ikey) != orig_sk:
        raise ValueError('title update does not match this base XEX (image key mismatch)')
    psk = aes_ecb_dec(new_sk, xexp[pso + 0x150:pso + 0x160])
    pd = xexp[phs:]; pd = pd[:len(pd) // 16 * 16]
    if enc == 1: pd = aes_cbc_dec(psk, pd)

    img = bytearray(base_image)
    if len(img) < new_isz: img += b'\0' * (new_isz - len(img))
    if iso: img[ito:ito + iss] = img[iso:iso + iss]
    p = blocks = ents = 0
    while bs:
        blk = pd[p:p + bs]
        if hashlib.sha1(blk).digest() != bh:
            raise ValueError('block %d hash mismatch' % blocks)
        nbs = struct.unpack('>I', blk[:4])[0]; nbh = blk[4:24]
        ents += _apply_delta(img, blk[24:], wb)
        p += bs; bs, bh = nbs, nbh; blocks += 1
    v = lambda x: '%d.%d.%d.%d' % (x >> 28, (x >> 24) & 15, (x >> 8) & 0xffff, x & 0xff)
    log('xexp %s -> %s: %d blocks, %d delta entries, image 0x%x' % (v(sver), v(tver), blocks, ents, new_isz))
    return bytes(H), bytes(img[:new_isz])
