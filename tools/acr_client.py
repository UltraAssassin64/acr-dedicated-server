#!/usr/bin/env python3
"""Minimal scripted client for acr-dedicated (PC protocol). Used by the integration test and handy
for poking a running server:  python3 tools/acr_client.py --host 127.0.0.1 --user alice --password pw
It speaks the same PRUDP v0 / RMC dialect as the game, verified against captures."""
import argparse, hashlib, hmac, os, socket, struct, time, urllib.request, zlib

ACCESS_KEY = b"rsp8iTUt"
SYN, CONNECT, DATA, DISCONNECT, PING = range(5)
ACK, RELIABLE, NEED_ACK, HAS_SIZE = 1, 2, 4, 8


def rc4(key, data):
    s = list(range(256)); j = 0
    for i in range(256):
        j = (j + s[i] + key[i % len(key)]) & 0xff; s[i], s[j] = s[j], s[i]
    out = bytearray(); i = j = 0
    for c in data:
        i = (i + 1) & 0xff; j = (j + s[i]) & 0xff; s[i], s[j] = s[j], s[i]
        out.append(c ^ s[(s[i] + s[j]) & 0xff])
    return bytes(out)


def checksum(data):
    words = len(data) // 4
    total = sum(struct.unpack_from("<%dI" % words, data)) & 0xffffffff
    tail = data[words * 4:]
    return (sum(ACCESS_KEY) + sum(tail) + sum(struct.pack("<I", total))) & 0xff


def enc_payload(plain):
    return rc4(b"CD&ML", b"\x00" + plain)


def dec_payload(wire):
    if not wire:
        return b""
    b = rc4(b"CD&ML", wire)
    return zlib.decompress(b[1:]) if b[0] else b[1:]


def kerberos_key(pid, password=b"UbiDummyPwd"):
    k = password
    for _ in range(65000 + pid % 1024):
        k = hashlib.md5(k).digest()
    return k


# ---- Quazal serialisation ------------------------------------------------------------------
def s_str(s):
    b = s.encode() + b"\0"
    return struct.pack("<H", len(b)) + b


def s_buf(b):
    return struct.pack("<I", len(b)) + b


def u32(*v):
    return struct.pack("<%dI" % len(v), *v)


class R:
    def __init__(self, b): self.b, self.o = b, 0
    def u8(self): self.o += 1; return self.b[self.o - 1]
    def u32(self): self.o += 4; return struct.unpack_from("<I", self.b, self.o - 4)[0]
    def u64(self): self.o += 8; return struct.unpack_from("<Q", self.b, self.o - 8)[0]
    def str(self):
        n = struct.unpack_from("<H", self.b, self.o)[0]; self.o += 2 + n
        return self.b[self.o - n:self.o - 1].decode(errors="replace")
    def buf(self):
        n = self.u32(); self.o += n; return self.b[self.o - n:self.o]
    def strlist(self): return [self.str() for _ in range(self.u32())]


class RmcError(Exception):
    pass


class Prudp:
    def __init__(self, sock, addr, vport, session):
        self.s, self.addr, self.vport, self.session = sock, addr, vport, session
        self.my_sig = struct.unpack("<I", os.urandom(4))[0]
        self.seq = 1
        self.call = 1
        self.frag = b""
        self.inbox = []        # complete RMC messages received (responses and server requests)
        # Like the game: deliver each server stream in order, keep only a few packets ahead
        # of the next expected one, and silently drop (no ACK) anything further ahead.
        self.rx_window = 8
        self.expect = {0: 1, RELIABLE: 1}
        self.held = {0: {}, RELIABLE: {}}

    def raw(self, typ, flags, seq, payload=b"", sig=0, connsig=None, frag=0):
        h = struct.pack("<BBBBIH", self.vport, 0x31, typ | flags << 3, self.session, sig, seq)
        if typ in (SYN, CONNECT):
            h += struct.pack("<I", connsig or 0)
        if typ == DATA:
            h += bytes([frag])
        if flags & HAS_SIZE:
            h += struct.pack("<H", len(payload))
        pk = h + payload
        self.s.sendto(pk + bytes([checksum(pk)]), self.addr)

    def recv_packet(self, timeout=3.0):
        self.s.settimeout(timeout)
        while True:
            d, a = self.s.recvfrom(4096)
            if len(d) > 1000:
                continue  # the game silently drops oversized packets
            if checksum(d[:-1]) != d[-1]:
                raise RuntimeError("bad checksum from server")
            src, dst, tf, sess, sig, seq = struct.unpack_from("<BBBBIH", d)
            if dst != self.vport:
                continue
            typ, flags = tf & 7, tf >> 3
            o = 10; connsig = None; frag = 0
            if typ in (SYN, CONNECT):
                connsig = struct.unpack_from("<I", d, o)[0]; o += 4
            if typ == DATA:
                frag = d[o]; o += 1
            if flags & HAS_SIZE:
                o += 2
            return typ, flags, seq, connsig, frag, d[o:-1]

    def connect(self, payload=b""):
        self.raw(SYN, NEED_ACK, 0, connsig=0)
        typ, flags, seq, server_sig, _, _ = self.recv_packet()
        assert typ == SYN and flags & ACK
        self.server_sig = server_sig
        self.raw(CONNECT, RELIABLE | NEED_ACK, 1, enc_payload(payload) if payload else b"", sig=server_sig,
                 connsig=self.my_sig)
        typ, flags, seq, _, _, pl = self.recv_packet()
        assert typ == CONNECT and flags & ACK, (typ, flags)
        self.seq = 2
        return dec_payload(pl)

    def send(self, msg):
        self.raw(DATA, RELIABLE | NEED_ACK, self.seq, enc_payload(msg), sig=self.server_sig)
        self.seq += 1

    def pump(self, timeout):
        typ, flags, seq, _, frag, pl = self.recv_packet(timeout)
        if flags & ACK or typ != DATA:
            return
        st = flags & RELIABLE
        ahead = (seq - self.expect[st]) & 0xffff
        if 0x8000 > ahead >= self.rx_window:
            return  # too far ahead: the game drops it and waits for the resend
        self.raw(DATA, ACK, seq, sig=self.server_sig, frag=frag)  # the game echoes the fragment byte
        if ahead >= 0x8000:
            return  # duplicate of something already delivered
        self.held[st][seq] = (frag, pl)
        while self.expect[st] in self.held[st]:
            f, p = self.held[st].pop(self.expect[st])
            self.expect[st] = (self.expect[st] + 1) & 0xffff
            if not st:
                self.inbox.append(dec_payload(p)); continue  # single-packet messages
            self.frag += dec_payload(p)
            if f == 0:
                self.inbox.append(self.frag); self.frag = b""

    def request(self, proto, method, params=b"", timeout=3.0):
        cid = self.call; self.call += 1
        head = bytes([proto | 0x80]) if proto < 0x7f else bytes([0xff]) + struct.pack("<H", proto)
        body = head + u32(cid, method) + params
        self.send(u32(len(body)) + body)
        end = time.time() + timeout
        while time.time() < end:
            for m in list(self.inbox):
                r = self._parse(m)
                if r and r[0] == "resp" and r[1] == cid:
                    self.inbox.remove(m)
                    if not r[2]:
                        raise RmcError("RMC %d.%d failed: %08x" % (proto, method, r[3]))
                    return r[3]
            try:
                self.pump(max(0.05, end - time.time()))
            except socket.timeout:
                break
        raise TimeoutError("no answer to %d.%d" % (proto, method))

    @staticmethod
    def _parse(m):
        b = m[4:]; p = b[0]; o = 1
        if p & 0x7f == 0x7f:
            proto = struct.unpack_from("<H", b, 1)[0]; o = 3
        else:
            proto = p & 0x7f
        if p & 0x80:
            cid, meth = struct.unpack_from("<II", b, o)
            return ("req", cid, proto, meth, b[o + 8:])
        ok = b[o]
        if ok:
            cid, meth = struct.unpack_from("<II", b, o + 1)
            return ("resp", cid, True, b[o + 9:])
        err, cid = struct.unpack_from("<II", b, o + 1)
        return ("resp", cid, False, err)

    def notifications(self, wait=0.5):
        end = time.time() + wait
        while time.time() < end:
            try:
                self.pump(max(0.05, end - time.time()))
            except socket.timeout:
                break
        out = []
        for m in list(self.inbox):
            r = self._parse(m)
            if r and r[0] == "req":
                out.append((r[2], r[3], r[4])); self.inbox.remove(m)
        return out


class Player:
    """One logged-in game client (auth + secure connection on one UDP socket, like the game)."""

    def __init__(self, host, user, password, http_port=80):
        self.host, self.user = host, user
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("0.0.0.0", 0))
        cfg = urllib.request.urlopen("http://%s:%d/OnlineConfigService.svc/GetOnlineConfig?onlineConfigID="
                                     "31ba374e5cb44188b8372a39ebd93c4b&target=client" % (host, http_port), timeout=3).read()
        import json
        vals = {e["Name"]: e["Values"][0] for e in json.loads(cfg)}
        url = vals["SandboxUrl"]
        a = dict(kv.split("=") for kv in url.split(":/", 1)[1].split(";"))
        self.auth = Prudp(self.sock, (a["address"], int(a["port"])), 0x3f, 0xf9)
        self.auth.connect()
        custom = s_str(user) + s_str("") + s_str(password)
        holder = s_str("UbiAuthenticationLoginCustomData") + u32(len(custom) + 4) + s_buf(custom)
        r = R(self.auth.request(10, 2, s_str(user) + holder))
        assert r.u32() == 0x00010001
        self.pid = r.u32()
        ticket = r.buf()
        surl = r.str()
        plain = rc4(kerberos_key(self.pid), ticket[:-16])
        assert hmac.new(kerberos_key(self.pid), ticket[:-16], hashlib.md5).digest() == ticket[-16:], "ticket HMAC"
        session_key, inner = plain[:16], R(plain[20:]).buf()
        s = dict(kv.split("=") for kv in surl.split(":/", 1)[1].split(";"))
        self.secure = Prudp(self.sock, (s["address"], int(s["port"])), 0x3e, 0x1a)
        check = struct.unpack("<I", os.urandom(4))[0]
        enc = rc4(session_key, u32(self.pid, 1, check))
        enc += hmac.new(session_key, enc, hashlib.md5).digest()
        resp = R(self.secure.connect(s_buf(inner) + s_buf(enc)))
        assert R(resp.buf()).u32() == (check + 1) & 0xffffffff, "secure connect check"
        local = "prudp:/address=%s;port=%d;sid=15" % self.sock.getsockname()
        r = R(self.secure.request(11, 4, u32(1) + s_str(local) + holder))
        assert r.u32() == 0x00010001 and r.u32() == self.pid
        self.public_url = r.str()

    def call(self, proto, method, params=b""):
        return self.secure.request(proto, method, params)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--http-port", type=int, default=80)
    ap.add_argument("--user", default="tester")
    ap.add_argument("--password", default="secret")
    a = ap.parse_args()
    p = Player(a.host, a.user, a.password, a.http_port)
    print("logged in: pid %d, public url %s" % (p.pid, p.public_url))
    print("credits:", R(p.call(7003, 6)).u32())


if __name__ == "__main__":
    main()
