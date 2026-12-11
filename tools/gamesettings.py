#!/usr/bin/env python3
"""Unpack, edit and repack the game-settings bundle (gamesettings_c16233.cxb) the server sends to
clients at login. Pure Python, no dependencies.

  gamesettings.py unpack bundle.cxb outdir/          # writes outdir/<entry>.xml + manifest.txt
  gamesettings.py pack outdir/ new.cxb               # re-pack (only edited entries are re-encoded)
  gamesettings.py set-min-players bundle.cxb new.cxb --private 1 [--public N] [--modes deathmatch,...]
  gamesettings.py show bundle.cxb                    # player limits per mode
  gamesettings.py add-npc-targets bundle.cxb new.cxb --modes deathmatch,wanted_2 [--npc-assassin] [--tutorial-ai]
                                                     # experiment: Training-mode NPC targets in real modes

Format (verified against the original file):
  directory: 40-byte name + 8-byte ASCII size per entry, then a 48-byte terminator record
  entry    : u32 uncompressed size | magic 33aafb5799fa0410 | u16 1 | u8 2 (LZO2A) | u32 0x8000 |
             chunks of [u8 1 | u32 compressed | u32 uncompressed | u32 adler32(compressed, 0) | data]
"""
import os, re, struct, sys, zlib

MAGIC = bytes.fromhex("33aafb5799fa0410")
CHUNK = 0x8000


# ---- LZO2A (decoder written from the format; greedy encoder) -------------------
def lzo2a_decompress(src, out_len):
    out = bytearray()
    ip = 0
    b = k = 0

    def need(j):
        nonlocal ip, b, k
        while k < j:
            b |= src[ip] << k
            ip += 1
            k += 8

    while True:
        need(1)
        bit = b & 1; b >>= 1; k -= 1
        if bit == 0:
            out.append(src[ip]); ip += 1
            continue
        need(1)
        bit = b & 1; b >>= 1; k -= 1
        if bit == 0:  # short match: length 2..5, offset 1..256
            need(2)
            t = 2 + (b & 3); b >>= 2; k -= 2
            pos = len(out) - 1 - src[ip]; ip += 1
        else:
            t = src[ip]; ip += 1
            pos = len(out) - ((t & 31) | (src[ip] << 5)); ip += 1
            t >>= 5
            if t == 0:
                t = 9
                while src[ip] == 0:
                    t += 255; ip += 1
                t += src[ip]; ip += 1
            else:
                if pos == len(out):
                    break
                t += 2
        for _ in range(t):
            out.append(out[pos]); pos += 1
    if len(out) != out_len:
        raise ValueError("LZO2A size mismatch: %d != %d" % (len(out), out_len))
    return bytes(out)


def lzo2a_literals(data):
    """Valid LZO2A stream made only of literals (1/8 larger than the input; simple and exact)."""
    out = bytearray()
    for i in range(0, len(data), 8):
        part = data[i:i + 8]
        out.append(0)  # 8 flag bits, all "literal"
        out += part
    # end marker: flag bits 1,1 then a long match with offset 0. Flags for the final group may need
    # a fresh flag byte if the last group was full.
    n = len(data) % 8
    if n == 0:
        out.append(0b11)
    else:
        # patch the last flag byte: bits n and n+1 set (next two flags after n literals)
        last_flag = len(out) - n - 1
        if n <= 6:
            out[last_flag] |= (1 << n) | (1 << (n + 1))
        else:  # n == 7: one bit left in this byte, the second comes from a new flag byte
            out[last_flag] |= 1 << 7
            out.append(1)
    out += b"\x20\x00"
    return bytes(out)


def lzo2a_compress(data):
    """Greedy LZO2A encoder (pure Python). Output decodes with liblzo2's lzo2a_decompress_safe.
    The game sizes its buffers for chunks that compress, so a literal-only stream (1/8 larger
    than the input) overflows them and crashes the client at "Updating Animus Parameters"."""
    out = bytearray()
    bits = []          # indices in `out` of the bytes that carry flag/length bits
    nb = 0             # bits written so far

    def put_bits(v, n):
        nonlocal nb
        for i in range(n):
            if nb == 8 * len(bits):
                bits.append(len(out)); out.append(0)
            if (v >> i) & 1:
                out[bits[nb >> 3]] |= 1 << (nb & 7)
            nb += 1

    n = len(data)
    head = {}
    i = 0
    MAX_OFF = 31 + (255 << 5)
    while i < n:
        best_len = best_off = 0
        if i + 2 < n:
            key = data[i:i + 3]
            cands = head.get(key)
            if cands:
                for j in reversed(cands[-32:]):
                    off = i - j
                    if off > MAX_OFF:
                        break
                    l = 3
                    while i + l < n and data[j + l] == data[i + l] and l < 2048:
                        l += 1
                    if l > best_len:
                        best_len, best_off = l, off
        if best_len == 0 and i + 1 < n and i >= 1:
            # 2-byte short match within 256
            for off in range(1, min(256, i) + 1):
                if data[i - off] == data[i] and data[i - off + 1] == data[i + 1]:
                    best_len, best_off = 2, off
                    break
        if best_len >= 2 and best_off <= 256 and best_len <= 5:
            put_bits(0b01, 2)                    # match, short
            put_bits(best_len - 2, 2)
            out.append(best_off - 1)
        elif best_len >= 3:
            put_bits(0b11, 2)                    # match, long
            if best_len <= 9:
                out.append(((best_len - 2) << 5) | (best_off & 31))
                out.append(best_off >> 5)
            else:
                out.append(best_off & 31)
                out.append(best_off >> 5)
                r = best_len - 9
                while r > 255:
                    out.append(0); r -= 255
                out.append(r)
        else:
            put_bits(0, 1)
            out.append(data[i])
            best_len = 1
        for k in range(i, min(i + best_len, n - 2)):
            head.setdefault(data[k:k + 3], []).append(k)
        i += best_len
    put_bits(0b11, 2)                            # end marker: long match with offset 0
    out += b"\x20\x00"
    return bytes(out)


# ---- bundle ---------------------------------------------------------------------------------
def read_bundle(blob):
    o, entries = 0, []
    while True:
        name = blob[o:o + 40].rstrip(b"\0")
        size = blob[o + 40:o + 48].rstrip(b"\0")
        if not re.fullmatch(rb"[a-z_0-9]+", name) or not size.isdigit():
            break
        entries.append([name.decode(), int(size)])
        o += 48
    terminator = blob[o:o + 48]
    o += 48
    out = []
    for name, size in entries:
        out.append((name, blob[o:o + size]))
        o += size
    return out, terminator, blob[o:]


def write_bundle(entries, terminator, trailer=b""):
    d = bytearray()
    for name, raw in entries:
        d += name.encode().ljust(40, b"\0") + str(len(raw)).encode().ljust(8, b"\0")
    d += terminator
    for _, raw in entries:
        d += raw
    return bytes(d) + trailer


def decode_entry(raw):
    total = struct.unpack_from("<I", raw)[0]
    if raw[4:12] != MAGIC:
        raise ValueError("unknown entry format")
    ver, typ = struct.unpack_from("<HB", raw, 12)
    if typ != 2:
        raise ValueError("unsupported compression type %d" % typ)
    o, out = 19, b""
    while len(out) < total:
        _, c, u, ck = struct.unpack_from("<BIII", raw, o)
        comp = raw[o + 13:o + 13 + c]
        if zlib.adler32(comp, 0) != ck:
            raise ValueError("chunk checksum mismatch")
        out += lzo2a_decompress(comp, u)
        o += 13 + c
    return out


def encode_entry(data):
    raw = bytearray(struct.pack("<I", len(data)) + MAGIC + struct.pack("<HBI", 1, 2, CHUNK))
    for i in range(0, max(len(data), 1), CHUNK):
        part = data[i:i + CHUNK]
        comp = lzo2a_compress(part)
        if len(comp) > len(part):
            raise ValueError("chunk does not compress; the game cannot load it")
        raw += struct.pack("<BIII", 1, len(comp), len(part), zlib.adler32(comp, 0)) + comp
    return bytes(raw)


def load(path):
    blob = open(path, "rb").read()
    # Accept both the bare bundle and a copy saved with its 4-byte RMC length prefix.
    if not re.fullmatch(rb"[a-z_0-9]+", blob[:40].rstrip(b"\0")):
        blob = blob[4:4 + struct.unpack_from("<I", blob)[0]]
    return read_bundle(blob)


def set_attr(xml, name, value):
    head_end = xml.index(b">", xml.index(b"<GameMode "))
    head = xml[:head_end]
    pat = re.compile(rb'(\s' + name.encode() + rb'=")[^"]*(")')
    if not pat.search(head):
        return xml  # only change limits a mode already defines
    head = pat.sub(rb"\g<1>" + str(value).encode() + rb"\g<2>", head, count=1)
    return head + xml[head_end:]


def main(argv):
    if len(argv) < 2:
        print(__doc__); return 2
    cmd = argv[1]
    if cmd == "unpack":
        entries, term, trailer = load(argv[2])
        os.makedirs(argv[3], exist_ok=True)
        with open(os.path.join(argv[3], "manifest.txt"), "w") as m:
            m.write("terminator %s\n" % term.hex())
            for name, raw in entries:
                xml = decode_entry(raw)
                open(os.path.join(argv[3], name + ".xml"), "wb").write(xml)
                open(os.path.join(argv[3], name + ".orig"), "wb").write(raw)
                m.write("%s %d\n" % (name, len(xml)))
        print("unpacked %d entries" % len(entries))
    elif cmd == "pack":
        src = argv[2]
        lines = open(os.path.join(src, "manifest.txt")).read().split("\n")
        term = bytes.fromhex(lines[0].split()[1])
        entries = []
        for ln in lines[1:]:
            if not ln.strip():
                continue
            name = ln.split()[0]
            xml = open(os.path.join(src, name + ".xml"), "rb").read()
            orig_path = os.path.join(src, name + ".orig")
            orig = open(orig_path, "rb").read() if os.path.exists(orig_path) else None
            if orig is not None and decode_entry(orig) == xml:
                entries.append((name, orig))           # untouched: keep Ubisoft's encoding
            else:
                entries.append((name, encode_entry(xml)))
                print("re-encoded", name)
        open(argv[3], "wb").write(write_bundle(entries, term))
    elif cmd in ("show", "set-min-players"):
        entries, term, trailer = load(argv[2])
        private = public = None
        modes = None
        if cmd == "set-min-players":
            args = argv[4:]
            for i, a in enumerate(args):
                if a == "--private": private = int(args[i + 1])
                if a == "--public": public = int(args[i + 1])
                if a == "--modes": modes = set(args[i + 1].split(","))
        out = []
        for name, raw in entries:
            if name.startswith("gamemode_"):
                xml = decode_entry(raw)
                mode = name[len("gamemode_"):]
                if cmd == "set-min-players" and (modes is None or mode in modes):
                    new = xml
                    if private is not None:
                        new = set_attr(new, "PrivateMinPlayers", private)
                        new = set_attr(new, "PlayerThresholdForEndSession",
                                       min(private, int(re.search(rb'PlayerThresholdForEndSession="(\d+)"', xml).group(1))))
                    if public is not None:
                        new = set_attr(new, "MinPlayers", public)
                    if new != xml:
                        raw = encode_entry(new)
                        xml = new
                head = xml[:xml.index(b">", xml.index(b"<GameMode "))].decode(errors="replace")
                vals = dict(re.findall(r'(\w+)="([^"]*)"', head))
                print("%-16s min %-2s private min %-2s max %-2s end below %s" % (
                    mode, vals.get("MinPlayers"), vals.get("PrivateMinPlayers", "-"), vals.get("MaxPlayers"),
                    vals.get("PlayerThresholdForEndSession")))
            out.append((name, raw))
        if cmd == "set-min-players":
            open(argv[3], "wb").write(write_bundle(out, term))
    elif cmd == "add-npc-targets":
        entries, term, trailer = load(argv[2])
        modes = set(argv[argv.index("--modes") + 1].split(",")) if "--modes" in argv else {"deathmatch"}
        training = decode_entry(dict(entries)["gamemode_training"])
        bricks = b"".join(re.findall(rb"<GBrick_Training(?:Targets|Events) [^>]*/>", training))
        out = []
        for name, raw in entries:
            if name.startswith("gamemode_") and name[9:] in modes:
                xml = decode_entry(raw)
                new = xml
                if b"GBrick_TrainingTargets" not in new:
                    new = new.replace(b"</GameMode>", bricks + b"</GameMode>")
                if "--tutorial-ai" in argv and b"IsTutorial=" not in new:
                    # The tutorial's NPC opponents: an NPC target in skin 63 and an NPC hunter in skin 57.
                    new = new.replace(b"<GameMode ", b'<GameMode IsTutorial="1" ReservedVIPSkin="63" '
                                      b'SecondReservedVIPSkin="57" UseAnimationForVIPDeath="true" ', 1)
                if "--npc-assassin" in argv and b"HasNPCAssassin" not in new:
                    new = new.replace(b"<GBrick_AssassinFeedback ", b'<GBrick_AssassinFeedback HasNPCAssassin="true" ', 1)
                if new != xml:
                    raw = encode_entry(new)
                    print("updated", name)
            out.append((name, raw))
        open(argv[3], "wb").write(write_bundle(out, term))
    else:
        print(__doc__); return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
