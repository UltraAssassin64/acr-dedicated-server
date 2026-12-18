#!/usr/bin/env python3
"""Decode a client `peerlog` file (see client/injector/peerlog.cpp).

S/R lines are UDP datagrams. Each is parsed as Quazal PRUDP v0 (the same layout as src/prudp/packet.h); the payload
is decrypted with RC4 "CD&ML" (fresh key per packet) and unpacked (compression byte, zlib). E/D lines are the
game's own plaintext at its RC4 encrypt/decrypt; --check matches them against the decrypted datagrams, which shows
whether the peer-to-peer link uses the same key.

  peerlog_decode.py <file> [--summary] [--skip ip[:port],...] [--only ip[:port],...] [--max N] [--check]
                    [--do [--classes doclasses.txt]]
"""
import argparse
import collections
import sys
import zlib

TYPES = ["SYN", "CONNECT", "DATA", "DISCONNECT", "PING", "USER", "?6", "?7"]
FLAGS = [(1, "ACK"), (2, "REL"), (4, "NEEDACK"), (8, "SIZE")]
STREAMS = {1: "DO", 2: "RV", 3: "RVSec", 4: "SBMGMT", 5: "NAT", 6: "SessDisc", 7: "NATEcho", 8: "Routing"}
KEY = b"CD&ML"


DO_TYPES = {0: "JOIN_REQUEST", 1: "JOIN_RESPONSE", 2: "UPDATE", 4: "DELETE", 5: "ACTION", 8: "CALL_OUTCOME",
            10: "RMC_CALL", 11: "RMC_RESPONSE", 13: "FETCH", 15: "BUNDLE", 17: "MIGRATION", 18: "CREATE_DUPLICA",
            19: "CREATE_AND_PROMOTE_DUPLICA", 20: "GET_PARTICIPANTS_REQUEST", 21: "GET_PARTICIPANTS_RESPONSE",
            0xff: "EOS"}
CLASSES = {}  # class id -> name (from a `doclasses` dump, --classes)


def h(v):
    c = v >> 22
    return "%08x(%s)" % (v, CLASSES.get(c, "c%d" % c))


def u(b, o, n):
    return int.from_bytes(b[o:o + n], "little")


def qstring(b, o):
    n = u(b, o, 2)
    return b[o + 2:o + 2 + n].rstrip(b"\0").decode("latin-1"), o + 2 + n


def do_describe(m, depth=0):
    """One Net-Z ObjDup message (type byte first; formats from the game's own message tracer @1cce360)."""
    if not m:
        return ["(empty)"]
    t = m[0]
    b = m[1:]
    name = DO_TYPES.get(t, "type%d" % t)
    pad = "    " * depth
    try:
        if t == 15:  # bundle: u32 length + message, repeated
            out = [pad + "BUNDLE %d B" % len(b)]
            o = 0
            while o + 4 <= len(b):
                n = u(b, o, 4)
                if n == 0 and o + 4 == len(b):
                    break  # bundles end with a zero length
                if n == 0 or o + 4 + n > len(b):
                    out.append(pad + "  (bundle parse stopped at %d: len %d) %s" % (o, n, b[o:o + 32].hex()))
                    break
                out += do_describe(b[o + 4:o + 4 + n], depth + 1)
                o += 4 + n
            return out
        if t == 0:  # AuthenticationInfo (3 x u8, 4 x u32, @1c75110) + StationIdentification (2 strings, 2 x u32)
            auth = "%d,%d,%d,%08x,%08x,%08x,%08x" % (b[0], b[1], b[2], u(b, 3, 4), u(b, 7, 4), u(b, 11, 4), u(b, 15, 4))
            s1, o = qstring(b, 19)
            s2, o = qstring(b, o)
            d = "JOIN_REQUEST auth %s station %r %r %08x %08x rest %s" % (auth, s1, s2, u(b, o, 4), u(b, o + 4, 4),
                                                                        b[o + 8:].hex())
        elif t == 1:  # 1 = accepted + 2 x u32, 2 = refused + reason string, else u32 (@1cb1380)
            d = "JOIN_RESPONSE %d: %s" % (b[0], ("%08x %08x" % (u(b, 1, 4), u(b, 5, 4))) if b[0] == 1 else b[1:].hex())
        elif t == 2:
            d = "UPDATE %s ds %d: %s" % (h(u(b, 0, 4)), b[4], b[5:].hex())
        elif t == 4:
            d = "DELETE %s" % h(u(b, 0, 4))
        elif t == 5:
            d = "ACTION %s method %d: %s" % (h(u(b, 0, 4)), u(b, 4, 2), b[6:].hex())
        elif t == 8:
            d = "CALL_OUTCOME call %d outcome %08x" % (u(b, 0, 2), u(b, 2, 4))
        elif t == 10:
            d = "RMC_CALL id %d flags %x src %s target %s method %d: %s" % (
                u(b, 0, 2), u(b, 2, 4), h(u(b, 6, 4)), h(u(b, 10, 4)), u(b, 14, 2), b[16:].hex())
        elif t == 11:
            d = "RMC_RESPONSE id %d: %s" % (u(b, 0, 2), b[2:].hex())
        elif t == 13:
            d = "FETCH %d %s from station %s" % (u(b, 0, 2), h(u(b, 2, 4)), h(u(b, 6, 4)))
        elif t == 17:
            d = "MIGRATION call %d from %s obj %s to %s: %s" % (u(b, 0, 2), h(u(b, 2, 4)), h(u(b, 6, 4)),
                                                              h(u(b, 10, 4)), b[14:].hex())
        elif t == 18:
            d = "CREATE_DUPLICA %s master %s flag %d: %s" % (h(u(b, 0, 4)), h(u(b, 4, 4)), b[8], b[9:].hex())
        elif t == 19:
            d = "CREATE_AND_PROMOTE_DUPLICA call %d %s master %s flag %d: %s" % (
                u(b, 0, 2), h(u(b, 2, 4)), h(u(b, 6, 4)), b[10], b[11:].hex())
        elif t == 0xff:
            d = "EOS station %s" % h(u(b, 0, 4))
        else:
            d = "%s: %s" % (name, b.hex())
    except (IndexError, ValueError):
        d = "%s (short): %s" % (name, b.hex())
    return [pad + d]


def load_classes(path):
    import re
    for ln in open(path, encoding="latin-1"):
        mm = re.match(r"class (\d+) \(handles \S+\) (\S+)", ln.strip())
        if mm:
            CLASSES[int(mm.group(1))] = mm.group(2)


def rc4(key, data):
    s = list(range(256))
    j = 0
    for i in range(256):
        j = (j + s[i] + key[i % len(key)]) & 255
        s[i], s[j] = s[j], s[i]
    out = bytearray(len(data))
    i = j = 0
    for k, c in enumerate(data):
        i = (i + 1) & 255
        j = (j + s[i]) & 255
        s[i], s[j] = s[j], s[i]
        out[k] = c ^ s[(s[i] + s[j]) & 255]
    return bytes(out)


def vport(b):
    return "%s:%d" % (STREAMS.get(b >> 4, "t%d" % (b >> 4)), b & 15)


def parse_prudp_all(d):
    """A datagram can hold several PRUDP packets back to back (each with HAS_SIZE): returns them all."""
    out = []
    o = 0
    while o < len(d):
        p = parse_prudp(d[o:], multi=True)
        if not p:
            break
        out.append(p)
        if not p.get("next"):
            break
        o += p["next"]
    return out


def parse_prudp(d, multi=False):
    if len(d) < 11:
        return None
    p = {"src": d[0], "dst": d[1], "type": d[2] & 7, "flags": d[2] >> 3, "session": d[3],
         "sig": int.from_bytes(d[4:8], "little"), "seq": int.from_bytes(d[8:10], "little")}
    q = 10
    if p["type"] in (0, 1):
        if len(d) < q + 5:
            return None
        p["csig"] = int.from_bytes(d[q:q + 4], "little")
        q += 4
    if p["type"] == 2:
        p["frag"] = d[q]
        q += 1
    end = len(d) - 1
    if p["flags"] & 8:
        sz = int.from_bytes(d[q:q + 2], "little")
        q += 2
        if q + sz > end:
            return None
        end = q + sz
        if multi and end + 1 < len(d):
            p["next"] = end + 1  # checksum byte, then the next packet
    if q > end:
        return None
    p["payload"] = d[q:end]
    return p


def unpack_plain(b):
    if b[0] == 0:
        return 0, b[1:]
    try:
        return b[0], zlib.decompress(b[1:])
    except zlib.error:
        return b[0], None


def unpack(wire, key=KEY):
    """Payload -> (compression byte, plaintext or None). Lobby links are RC4 "CD&ML"; peer-to-peer (DO stream)
    payloads are NOT encrypted, so a payload that only makes sense unencrypted is taken as is."""
    if not wire:
        return 0, b""
    c, plain = unpack_plain(rc4(key, wire))
    if plain is not None and (c != 0 or len(wire) < 2):
        return c, plain
    c2, plain2 = unpack_plain(wire)
    if plain2 is not None and (c2 != 0 or plain is None):
        return c2, plain2
    return c, plain


def read(path):
    for ln in open(path, encoding="latin-1"):
        if ln.startswith("#"):
            continue
        t = ln.split()
        if len(t) < 4:
            continue
        rec = {"ms": int(t[0]), "tid": int(t[1]), "kind": t[2], "raw": ln.rstrip("\n")}
        if rec["kind"] in "SR":
            rec["addr"] = t[3]
            rec["ret"] = t[t.index("ret") + 1] if "ret" in t else ""
        else:
            rec["obj"] = t[4]
            rec["ret"] = t[t.index("ret") + 1] if "ret" in t else ""
        i = t.index("len")
        rec["len"] = int(t[i + 1])
        hx = t[i + 4] if len(t) > i + 3 and t[i + 2] == "cut" else (t[i + 2] if len(t) > i + 2 else "")
        rec["data"] = bytes.fromhex(hx)
        rec["cut"] = len(rec["data"]) < rec["len"]
        yield rec


def match(addr, lst):
    return any(addr == a or addr.split(":")[0] == a for a in lst)


def flags_text(f):
    return "|".join(n for b, n in FLAGS if f & b) or "-"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("file")
    ap.add_argument("--summary", action="store_true", help="per peer / per stream counts only")
    ap.add_argument("--skip", default="", help="addresses to leave out (e.g. the lobby server)")
    ap.add_argument("--only", default="", help="addresses to keep")
    ap.add_argument("--max", type=int, default=0, help="stop after N datagrams")
    ap.add_argument("--check", action="store_true", help="match E/D plaintext records against the datagrams")
    ap.add_argument("--hex", type=int, default=96, help="plaintext bytes to print per packet (0 = all)")
    ap.add_argument("--do", action="store_true", help="also decode DATA payloads as Net-Z object messages "
                    "(fragments joined) for streams other than the lobby's RV/RVSec")
    ap.add_argument("--classes", help="`doclasses` console output, to name object handles")
    a = ap.parse_args()
    skip = [x for x in a.skip.split(",") if x]
    only = [x for x in a.only.split(",") if x]

    if a.classes:
        load_classes(a.classes)
    recs = list(read(a.file))
    frags = {}  # (addr, dir, vports) -> joined fragments
    seen = set()  # (addr, dir, vports, seq) of DATA already decoded (resends)
    plain_sent = collections.defaultdict(list)  # (tid) -> recent E plaintexts
    keys = [r for r in recs if r["kind"] == "K"]
    for k in keys:
        print("key rc4 %s: %r (%s)" % (k["obj"], k["data"], k["data"].hex()))

    stats = collections.Counter()
    n = 0
    e_by_text = set(r["data"] for r in recs if r["kind"] == "E")
    d_by_text = set(r["data"] for r in recs if r["kind"] == "D")
    matched = collections.Counter()
    for r in recs:
        if r["kind"] not in "SR":
            continue
        if skip and match(r["addr"], skip):
            continue
        if only and not match(r["addr"], only):
            continue
        n += 1
        if a.max and n > a.max:
            break
        pkts = parse_prudp_all(r["data"])
        if not pkts:
            stats[(r["addr"], r["kind"], "not-prudp")] += 1
            if not a.summary:
                print("%d %s %-21s len %4d not PRUDP: %s" % (r["ms"], r["kind"], r["addr"], r["len"], r["data"][:48].hex()))
            continue
        for p in pkts:
            comp, plain = unpack(p["payload"]) if p["payload"] else (0, b"")
            wire_plain = rc4(KEY, p["payload"]) if p["payload"] else b""
            if a.check and p["payload"]:
                pool = e_by_text if r["kind"] == "S" else d_by_text
                matched[(r["kind"], wire_plain in pool)] += 1
            key = (r["addr"], r["kind"], "%s>%s %s" % (vport(p["src"]), vport(p["dst"]), TYPES[p["type"]]))
            stats[key] += 1
            if a.summary:
                continue
            line = "%d %s %-21s %s>%s %-10s %-16s s%02x sig %08x seq %5d" % (
                r["ms"], r["kind"], r["addr"], vport(p["src"]), vport(p["dst"]), TYPES[p["type"]], flags_text(p["flags"]),
                p["session"], p["sig"], p["seq"])
            if "csig" in p:
                line += " csig %08x" % p["csig"]
            if "frag" in p:
                line += " frag %d" % p["frag"]
            if p["payload"]:
                if plain is None:
                    line += " | zlib(%d) FAILED, raw %s" % (comp, wire_plain[:32].hex())
                else:
                    shown = plain if a.hex == 0 else plain[:a.hex]
                    line += " | %s%d B: %s%s" % ("z " if comp else "", len(plain), shown.hex(), "..." if len(shown) < len(plain) else "")
            print(line)
            if a.do and p["type"] == 2 and p["payload"] and plain is not None and (p["dst"] >> 4) not in (2, 3) \
                    and (p["src"] >> 4) not in (2, 3):
                k = (r["addr"], r["kind"], p["src"], p["dst"], p["flags"] & 2)  # reliable and unreliable count seq apart
                if (k, p["seq"]) in seen:
                    continue
                seen.add((k, p["seq"]))
                frags.setdefault(k, bytearray()).extend(plain)
                if p.get("frag", 0) == 0:
                    msg = bytes(frags.pop(k))
                    # A DO-stream payload is a run of {u32 length, ObjDup message}.
                    o = 0
                    while o + 4 <= len(msg):
                        n = u(msg, o, 4)
                        if n == 0 or o + 4 + n > len(msg):
                            print("      (framing stopped at %d: len %d) %s" % (o, n, msg[o:o + 32].hex()))
                            break
                        for dl in do_describe(msg[o + 4:o + 4 + n]):
                            print("      " + dl)
                        o += 4 + n
    if a.check:
        print("check (datagram payload found among the game's own plaintext):", dict(matched))
    print("\nsummary (address, dir, stream/type): count")
    for k, v in sorted(stats.items()):
        print("  %-21s %s %-30s %d" % (k[0], k[1], k[2], v))


if __name__ == "__main__":
    sys.exit(main())
