#!/usr/bin/env python3
"""Decode a client `peerlog` file (see client/injector/peerlog.cpp).

S/R lines are UDP datagrams. Each is parsed as Quazal PRUDP v0 (the same layout as src/prudp/packet.h); the payload
is decrypted with RC4 "CD&ML" (fresh key per packet) and unpacked (compression byte, zlib). E/D lines are the
game's own plaintext at its RC4 encrypt/decrypt; --check matches them against the decrypted datagrams, which shows
whether the peer-to-peer link uses the same key.

  peerlog_decode.py <file> [--summary] [--skip ip[:port],...] [--only ip[:port],...] [--max N] [--check]
"""
import argparse
import collections
import sys
import zlib

TYPES = ["SYN", "CONNECT", "DATA", "DISCONNECT", "PING", "USER", "?6", "?7"]
FLAGS = [(1, "ACK"), (2, "REL"), (4, "NEEDACK"), (8, "SIZE")]
STREAMS = {1: "DO", 2: "RV", 3: "RVSec", 4: "SBMGMT", 5: "NAT", 6: "SessDisc", 7: "NATEcho", 8: "Routing"}
KEY = b"CD&ML"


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


def parse_prudp(d):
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
    if q > end:
        return None
    p["payload"] = d[q:end]
    return p


def unpack(wire, key=KEY):
    """Decrypted payload -> (compression byte, plaintext or None)."""
    if not wire:
        return 0, b""
    b = rc4(key, wire)
    if b[0] == 0:
        return 0, b[1:]
    try:
        return b[0], zlib.decompress(b[1:])
    except zlib.error:
        return b[0], None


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
    a = ap.parse_args()
    skip = [x for x in a.skip.split(",") if x]
    only = [x for x in a.only.split(",") if x]

    recs = list(read(a.file))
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
        p = parse_prudp(r["data"])
        if not p:
            stats[(r["addr"], r["kind"], "not-prudp")] += 1
            if not a.summary:
                print("%d %s %-21s len %4d not PRUDP: %s" % (r["ms"], r["kind"], r["addr"], r["len"], r["data"][:48].hex()))
            continue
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
    if a.check:
        print("check (datagram payload found among the game's own plaintext):", dict(matched))
    print("\nsummary (address, dir, stream/type): count")
    for k, v in sorted(stats.items()):
        print("  %-21s %s %-30s %d" % (k[0], k[1], k[2], v))


if __name__ == "__main__":
    sys.exit(main())
