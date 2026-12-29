#!/usr/bin/env python3
"""Starts acr-dedicated on high ports and drives two scripted players through login, friends,
matchmaking, end-of-match writes and the store. Usage: integration_test.py path/to/acr-dedicated"""
import os, re, struct, subprocess, sys, tempfile, time, urllib.error, urllib.request
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gamesettings
import rules_gen
from acr_client import Player, R, s_str, u32, RmcError

def main():
    exe = os.path.abspath(sys.argv[1])
    work = tempfile.mkdtemp(prefix="acr-it-")
    # Bigger than the real file (210 KB) and incompressible, so it needs >255 fragments and
    # exercises the send window against the client's small receive window.
    # The front is a real bundle with a small level table: level 1 at 0 XP, 2 at 1000, 3 at 3000, 4 at 9000.
    levels = "<root>" + "".join('<XPElement memberName="Elements"><XP value="%d" /></XPElement>' % x for x in (0, 1000, 3000, 9000)) + "</root>"
    entries = [("globalparams", gamesettings.encode_entry(b"<root>" + b"x" * 200 + b'<MaxTimeNotMoving value="360.0" /></root>')),
               ("levelxpmanager", gamesettings.encode_entry(levels.encode()))]
    gs = gamesettings.write_bundle(entries, bytes(48)) + os.urandom(300000)
    with open(os.path.join(work, "gs.cxb"), "wb") as f:
        f.write(gs)
    with open(os.path.join(work, "acr.ini"), "w") as f:
        f.write("public_ip = 127.0.0.1\nhttp_port = 18080\nauth_port = 31056\nsecure_port = 35658\n"
                "nat_port1 = 31058\nnat_port2 = 31059\nrelay_port_base = 33000\nrelay_slots = 4\ndata_dir = %s/data\ngamesettings_path = %s/gs.cxb\n"
                % (work, work))
    # Bot roster: one bot with its own (default) look, one showing Alice's look.
    os.makedirs(os.path.join(work, "data"), exist_ok=True)
    with open(os.path.join(work, "data", "bots.txt"), "w") as f:
        f.write("# test roster\nEzioAuditore min=40 max=60\nMajorNelson look=Alice skill=hard\n")
    srv = subprocess.Popen([os.path.abspath(exe), "-c", os.path.join(work, "acr.ini")], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, cwd=work)
    time.sleep(0.5)
    ok = False
    try:
        a = Player("127.0.0.1", "Alice", "pw1", 18080)
        b = Player("127.0.0.1", "Bob", "pw2", 18080)
        assert a.pid != b.pid
        try:
            Player("127.0.0.1", "alice", "wrong", 18080); raise AssertionError("wrong password accepted")
        except RmcError:
            pass
        # Game settings blob
        r = R(a.call(24, 4, u32(0) + s_str("gamesettings_c16233.cxb")))
        blob = r.buf()
        assert blob == gs, (len(blob), blob[:20])
        assert r.u8() == 1, "24.4 must end with the found flag"
        assert r.o == len(r.b), "trailing bytes after 24.4 reply"
        # 29.3 GetAccount: layout must match the original byte for byte (an
        # extra zero byte after the email froze the real game after login)
        r = R(a.call(29, 3, b""))
        assert r.str() == str(a.pid) and r.str() == "Alice"
        assert r.b[r.o:r.o + 10] == bytes.fromhex("01000000000000000000"); r.o += 10
        assert r.str() == "Alice@acr.local"
        assert r.b[r.o:] == bytes.fromhex("000000000000000000000000030042450000000100000100000100000000000001"), r.b[r.o:].hex()
        r = R(a.call(113, 7, u32(0, 50) + s_str("gamesettings_c18634_V*.cxb")))
        assert r.u32() == 1 and r.str() == "gamesettings_c16233.cxb"
        # Friends: Alice asks Bob, Bob accepts
        r = R(a.call(20, 3, u32(b.pid, 0) + s_str("Alice")))
        assert r.u32() == b.pid and r.str() == "Bob"
        n = b.secure.notifications()
        assert any(p == 14 and R(x).u32() == a.pid for p, m, x in n), n
        assert b.call(20, 5, u32(a.pid)) == b"\x01"
        r = R(a.call(20, 12, b"\x01\x00"))
        assert r.u32() == 1 and r.u32() == b.pid and r.str() == "Bob"
        # Matchmaking: Alice hosts, Bob finds and joins
        # Easy Deathmatch (mode 1): the mode id was once taken for the number of players it holds
        attrs = [(3, 8), (4, 0), (0x6c, 1), (0x74, 5), (0x75, 1), (0x6b, 1), (0x64, 0x2fd3f198), (0x70, 0), (0x72, 2)]
        params = u32(1, len(attrs)) + b"".join(u32(k, v) for k, v in attrs)
        r = R(a.call(42, 1, params)); assert r.u32() == 1; gid = r.u32()
        a.call(42, 21, u32(1) + s_str(a.public_url))
        a.call(42, 8, u32(1, gid, 0, 1, a.pid))
        q = [(0x6c, 2), (0x6b, 1), (0x64, 0x2fd3f198), (0x70, 2), (0x72, 2)]
        r = R(b.call(42, 7, u32(1, 3, len(q)) + b"".join(u32(k, v) for k, v in q)))
        assert r.u32() == 1, "search found nothing"
        assert r.u32() == 1 and r.u32() == gid and r.u32() == a.pid
        urls = r.strlist()
        assert urls[0] == a.public_url and len(urls) == 2 and "port=3300" in urls[1], urls
        relay_port = int(urls[1].split("port=")[1].split(";")[0])
        at = [(r.u32(), r.u32()) for _ in range(r.u32())]
        assert at[-2:] == [(5, 1), (6, 0)] and at[:-2] == attrs, at
        assert r.o == len(r.b), "trailing bytes after 42.7 reply"
        # A private match (no public slots) is never found by a search
        priv = [(3, 0), (4, 8)] + attrs[2:]
        a.call(42, 2, u32(1, gid, len(priv)) + b"".join(u32(k, v) for k, v in priv))
        r = R(b.call(42, 7, u32(1, 3, len(q)) + b"".join(u32(k, v) for k, v in q)))
        assert r.u32() == 0, "search found a private match"
        a.call(42, 2, u32(1, gid, len(attrs)) + b"".join(u32(k, v) for k, v in attrs))
        # 42.24 with an empty list: the caller's own sessions, each followed by its participants
        r = R(a.call(42, 24, u32(1, 0)))
        assert r.u32() == 1 and r.u32() == 1 and r.u32() == gid and r.u32() == a.pid
        r.strlist(); [(r.u32(), r.u32()) for _ in range(r.u32())]
        assert [r.u32() for _ in range(r.u32())] == [a.pid] and r.o == len(r.b), r.b.hex()
        # The host adds Bob: both get one "joined" event naming the host, as in the captures
        # ({u32 host, u32 3001, u32 host, u32 session, string "", u32 session type}).
        a.secure.notifications(0.2); b.secure.notifications(0.2)
        def events(who): return [x for p, m, x in who.secure.notifications() if p == 14]
        joined = u32(a.pid, 3001, a.pid, gid) + s_str("") + u32(1)
        a.call(42, 8, u32(1, gid, 1, b.pid, 0))
        assert events(a) == [joined] and events(b) == [joined]
        # Bob is removed and hears it too (7002 names who left), then is added again and leaves by himself
        left = u32(b.pid, 7002, b.pid, gid) + s_str("") + u32(1)
        a.call(42, 9, u32(1, gid, 1, b.pid))
        assert events(a) == [left] and events(b) == [left]
        a.call(42, 8, u32(1, gid, 1, b.pid, 0)); events(a), events(b)
        b.call(42, 5, u32(1, gid))
        assert events(a) == [left] and events(b) == []
        a.call(42, 8, u32(1, gid, 1, b.pid, 0)); events(a), events(b)
        # A message to the session reaches everyone in it, the sender too ("leave with group" waits for it)
        text = "02000000" + "00" * 12
        a.call(42, 20, u32(1, gid) + s_str(text))
        message = u32(a.pid, 7012, a.pid, gid) + s_str(text) + u32(1)
        assert events(a) == [message] and events(b) == [message]
        # Presence data (109.1) comes back for friends' status (109.2)
        b.call(109, 1, u32(11) + s_str("00100000004000000010000000900000"))
        assert a.call(109, 2, u32(1, b.pid)) == u32(1, b.pid) + b"\x01" + u32(105) + s_str("00100000004000000010000000900000")
        b.call(3, 1, u32(1) + s_str(a.public_url))
        n = a.secure.notifications()
        assert any(p == 3 and m == 2 for p, m, x in n), n
        # Relay: Bob -> Alice's relay port arrives at Alice from Bob's relay port, and back
        b.sock.sendto(b"\x51\x51hello", ("127.0.0.1", relay_port))
        a.sock.settimeout(2)
        while True:
            d, src = a.sock.recvfrom(2048)
            if d == b"\x51\x51hello":
                break
        assert src[1] != relay_port and 33000 <= src[1] < 33004, src
        a.sock.sendto(b"\x51\x51back", src)
        b.sock.settimeout(2)
        while True:
            d, src2 = b.sock.recvfrom(2048)
            if d == b"\x51\x51back":
                break
        assert src2[1] == relay_port, src2
        # Host leaves: Bob's game asks to migrate the session first (42.4), then Alice removes
        # everyone and abandons the old one. Bob must get a new key that he hosts, and it must
        # survive Alice tearing the old session down.
        r = R(b.call(42, 4, u32(1, gid))); assert r.u32() == 1; mid = r.u32()
        assert mid != gid and r.o == len(r.b), r.b.hex()
        a.call(42, 9, u32(1, gid, 1, a.pid)); a.call(42, 9, u32(1, gid, 1, b.pid)); a.call(42, 23, u32(1, gid))
        r = R(b.call(42, 6, u32(1, mid)))
        assert r.u32() == 1 and r.u32() == mid and r.u32() == b.pid
        r = R(b.call(42, 24, u32(1, 0)))
        assert r.u32() == 1 and r.u32() == 1 and r.u32() == mid
        # A late MigrateSession for the already closed old key still lands in the same session
        r = R(b.call(42, 4, u32(1, gid))); assert r.u32() == 1 and r.u32() == mid
        b.call(42, 5, u32(1, mid))
        # Bots in matchmaking: alone in a public match for two, Alice gets a bot. Bob's search still finds that match, and the
        # bot leaves for him. In the match he left twice he isn't put again.
        def seats():
            r = R(a.call(42, 6, u32(1, gid))); r.u32(), r.u32(), r.u32(), r.strlist()
            return dict((r.u32(), r.u32()) for _ in range(r.u32()))[5]
        def soon(what, want):
            for _ in range(40):
                if what() == want: return
                time.sleep(0.1)
            raise AssertionError((what(), want))
        def search(who):
            r = R(who.call(42, 7, u32(1, 3, len(q)) + b"".join(u32(k, v) for k, v in q)))
            return r.u32()
        srv.stdin.write(b"bot matchmaking on wait=1 come_go=off\n"); srv.stdin.flush()
        two = [(3, 2)] + attrs[1:]
        r = R(a.call(42, 1, u32(1, len(two)) + b"".join(u32(k, v) for k, v in two))); r.u32(); gid = r.u32()
        a.call(42, 8, u32(1, gid, 0, 1, a.pid))
        assert seats() == 1
        soon(seats, 2)
        assert search(b) == 1
        soon(seats, 1)
        for i in range(2):
            assert search(b) == 1
            a.call(42, 8, u32(1, gid, 1, b.pid, 0)); time.sleep(0.5)
            b.call(42, 5, u32(1, gid)); time.sleep(0.5)
        assert search(b) == 0, "offered a match he left twice"
        srv.stdin.write(b"bot matchmaking off\nbot leave all\n"); srv.stdin.flush()
        a.call(42, 23, u32(1, gid)); time.sleep(0.5)
        assert open(os.path.join(work, "data", "server-settings.txt")).read() == "bot matchmaking off wait=1 failed=0 free=0 come_go=off\n"
        srv.stdin.write(b"bot matchmaking wait=25 come_go=on\n"); srv.stdin.flush()
        a.secure.notifications(0.2); b.secure.notifications(0.2)
        # End of match: credits + stats, then read back like the game does
        assert R(a.call(7003, 4, u32(42))).u32() == 15 + 42
        def stat(i, v, method): return bytes([i]) + u32(v & 0xffffffff, 12, 43437304, 12, 16) + s_str("") + b"\x01" + bytes([method])
        for xp in (800, 5450):
            a.call(108, 2, u32(1, 1, 2) + stat(1, xp, 0) + stat(19, xp, 3))
        r = R(b.call(108, 3, u32(1, 1, 2, 1, 19) + u32(1) + s_str("Alice")))
        assert r.u32() == 1 and r.u32() == a.pid and r.str() == "Alice"
        assert r.u32() == 1 and r.u32() == 1 and r.u64() == 0 and r.u32() == 2
        assert r.u8() == 1 and r.u32() == 6250
        # Bots: readable like players, never loginable, look board 9 can come from another account
        try:
            Player("127.0.0.1", "EzioAuditore", "x", 18080); raise AssertionError("bot login accepted")
        except RmcError:
            pass
        r = R(b.call(108, 3, u32(1, 1, 1, 1) + u32(1) + s_str("EzioAuditore")))   # a profile of its own
        assert r.u32() == 1; r.u32(); r.str(); r.u32(); r.u32(); r.u64(); r.u32(); r.u8()
        assert r.u32() >= 3000
        def look(name):
            r = R(b.call(108, 3, u32(1, 9, 5, 1, 2, 3, 4, 5) + u32(1) + s_str(name)))
            assert r.u32() == 1
            r.u32(); assert r.str() == name
            assert r.u32() == 1 and r.u32() == 9 and r.u64() == 0 and r.u32() == 5
            vals = []
            for _ in range(5):
                r.u8(); vals.append(r.u32()); r.o += 16; r.str(); r.u8(); r.u8()
                for _ in range(2): r.u32(); r.o += 16; r.str(); r.u8()
            return vals
        assert look("EzioAuditore") == [0xd2d2fdbe, 0x5fa1f0aa, 0xff000000, 0xca719372, 0xff000000], look("EzioAuditore")
        a.call(108, 2, u32(1, 9, 1) + stat(1, 0x11223344, 2))
        assert look("MajorNelson")[0] == 0x11223344
        # Community protocol 250: hello, bot list with per-player ratings, match report
        r = R(a.call(250, 1, u32(1)))
        assert r.u32() == 1 and r.u32() & 1
        def bots_for(*players):
            r = R(a.call(250, 2, u32(len(players)) + b"".join(s_str(p) for p in players)))
            fill = r.u32(); out = {}
            for _ in range(r.u32()):
                r.u32(); name = r.str(); look_acc = r.str(); out[name] = (look_acc, r.u32(), r.str())
            return fill, out
        fill, bots = bots_for("Alice")
        assert fill == 0 and bots["EzioAuditore"] == ("EzioAuditore", 50, "adaptive"), bots
        assert bots["MajorNelson"] == ("Alice", 75, "hard"), bots
        def report(bot_score, alice_score):
            r = R(a.call(250, 3, u32(1) + s_str("EzioAuditore") + u32(bot_score) + u32(1) + s_str("Alice") + u32(alice_score)))
            assert r.u32() == 1 and r.str() == "EzioAuditore" and r.str() == "Alice"
            return r.u32()
        ratings = [report(500, 3000) for _ in range(10)]   # Alice keeps winning: the bot gets harder
        assert ratings[0] == 51 and ratings[-1] == 60, ratings   # capped by max=60
        assert bots_for("Alice")[1]["EzioAuditore"][1] == 60
        assert bots_for("Bob")[1]["EzioAuditore"][1] == 50       # per player
        assert bots_for("Alice", "Bob")[1]["EzioAuditore"][1] == 55
        # Store purchase
        r = R(a.call(7003, 10, u32(1, 684, 5)))
        assert r.u8() == 1 and r.u32() == 52
        r = R(a.call(7003, 10, u32(1, 685, 9999)))
        assert r.u8() == 0
        r = R(a.call(7003, 11))   # what she bought comes back at the next login
        assert r.u32() == 1 and r.u32() == 684 and r.u64() > 0
        # Live profile changes: own account only, and only from a game console
        def profile(query, console=True, what="profile"):
            req = urllib.request.Request("http://127.0.0.1:18080/acr/%s?" % what + query)
            if console: req.add_header("X-ACR-Console", "1")
            try:
                return 200, urllib.request.urlopen(req, timeout=5).read().decode()
            except urllib.error.HTTPError as e:
                return e.code, e.read().decode()
        code, t = profile("name=Alice")
        assert code == 200 and "revision 0\nxp 6250\n" in t and "credits 52\n" in t, t
        code, t = profile("name=alice&xp=12345&credits=700")
        assert code == 200 and "revision 2\nxp 12345\n" in t and "credits 700\n" in t, t
        assert R(a.call(7003, 6)).u32() == 700
        # The injector makes the game ask for its profile again on the same connection
        r = R(a.call(108, 3, u32(1, 1, 1, 1) + u32(1) + s_str("Alice")))
        assert r.u32() == 1 and r.u32() == a.pid and r.str() == "Alice"
        assert r.u32() == 1 and r.u32() == 1 and r.u64() == 0 and r.u32() == 1
        assert r.u8() == 1 and r.u32() == 12345
        assert profile("name=Alice&xp=1", console=False)[0] == 403
        assert profile("name=Alice&credits=-5")[0] == 400
        assert profile("name=EzioAuditore&xp=1")[0] == 403 and profile("name=Nobody&xp=1")[0] == 403
        srv.stdin.write(b"profile Alice credits 33\n"); srv.stdin.flush()
        for _ in range(50):
            t = profile("name=Alice")[1]
            if "credits 33\n" in t: break
            time.sleep(0.1)
        assert "revision 3\nxp 12345\n" in t and "credits 33\n" in t, t
        # A bonus changes what a match gives; the player's game is told to load the new total (one revision up)
        srv.stdin.write(b"bonus xp 2 min 100 max 3000\nbonus credits 1.5\nprofile Alice credits 40\n"); srv.stdin.flush()
        for _ in range(50):
            if "credits 40\n" in profile("name=Alice")[1]: break
            time.sleep(0.1)
        for earned, total in ((10, 12445), (200, 12845), (2000, 15845), (0, 15845)):
            a.call(108, 2, u32(1, 1, 1) + stat(1, earned, 0))
            t = profile("name=Alice")[1]
            assert "xp %d\n" % total in t, t
        assert "revision 7\n" in t and "prestige 0\n" in t, t
        assert R(a.call(7003, 4, u32(10))).u32() == 55
        srv.stdin.write(b"bonus xp 1 min 0 max 0\nbonus credits 1\nprofile Alice credits 41\n"); srv.stdin.flush()
        for _ in range(50):
            if "credits 41\n" in profile("name=Alice")[1]: break
            time.sleep(0.1)
        # The BOTS page: the settings come with the profile, changes go to /acr/match
        t = profile("name=Alice")[1]
        def settings(**want):
            dials = dict(notice=50, stealth=50, reaction=50, abilities=75, breakers=50, climbs=50, hide=30, check=50)
            v = dict(dict(bots=-1, difficulty=1, attack=1, near=0, set=0), **dials)
            v.update(want)
            return "".join("match_%s %d\n" % kv for kv in v.items())
        hard = dict(notice=80, stealth=80, reaction=85, abilities=95, breakers=90, climbs=90, hide=60, check=85)
        match = lambda q, **kw: profile("name=Alice&" + q, what="match", **kw)
        assert settings() in t, t
        def mark(): return "rules %s\n" % re.search(r"^rules (\w+)$", profile("name=Alice")[1], re.M).group(1)
        code, t = match("bots=0&difficulty=2&attack=0&near=40&set=10")
        assert code == 200 and t == settings(difficulty=2, attack=0, near=40, set=10, **hard) + mark(), t
        assert match("notice=10")[1] == settings(difficulty=3, attack=0, near=40, set=10, **dict(hard, notice=10)) + mark()
        assert match("bots=8")[0] == 400 and match("near=x")[0] == 400 and match("set=99")[0] == 400 and match("stealth=101")[0] == 400
        assert match("bots=1", console=False)[0] == 403 and profile("name=Nobody&bots=1", what="match")[0] == 403
        assert match("bot=Alice&notice=1")[0] == 400 and match("bot=Nobody&remove=1")[0] == 400
        # What bots were set to is kept, as the server window takes it
        def saved(): return open(os.path.join(work, "data", "server-settings.txt")).read()
        assert saved() == "bot difficulty breakers=90 climbs=90 hide=60 check=85 notice=10 abilities=95 stealth=80 reaction=85\n" \
                          "bot attack off\nbot near 40\nbot set Disruptor\n", saved()
        assert match("difficulty=1&attack=1&near=0&set=0") == (200, settings() + mark()) and saved() == ""
        # SERVER SETTINGS: the rules go into the game settings under a new name, and the old ones stay available to a
        # game that is just loading them. Games that run get the values, and a mark that says when to ask for them.
        def values(): return profile("name=Alice", what="rules")[1]
        def rule(key, v): return "rule.%d=%s" % (rules_gen.rule_id(key), v)
        def now(key): return re.search(r"^rule %d (\d+) (\d+)$" % rules_gen.rule_id(key), values(), re.M).groups()
        standard, was = mark(), values()
        assert re.search(r"^global 0 MaxTimeNotMoving 600$", was, re.M) is None and "\nglobal " in "\n" + was, was
        assert profile("name=Nobody", what="rules")[0] == 403
        t = match("&".join([rule("idle", 10), rule("xp", 205), rule("credits", 50)]))
        assert t == (200, settings() + mark()) and now("idle")[0] == "10" and now("xp") == ("205", "100") and now("credits")[0] == "50"
        assert match(rule("idle", 0))[0] == 400 and match(rule("most", 1))[0] == 400 and match(rule("idle", "x"))[0] == 400 and match("rule.5=1")[0] == 400
        assert mark() != standard and re.search(r"^global 0 MaxTimeNotMoving 600$", values(), re.M), values()
        assert R(a.call(24, 4, u32(0) + s_str("gamesettings_c16233.cxb"))).buf() == gs
        r = R(a.call(113, 7, u32(0, 50) + s_str("gamesettings_c18634_V*.cxb"))); r.u32(); name = r.str()
        assert name.startswith("gamesettings_c16233_r"), name
        r = R(a.call(24, 4, u32(0) + s_str(name)))
        got = dict(gamesettings.read_bundle(r.buf())[0])
        assert b'<MaxTimeNotMoving value="600.0" />' in gamesettings.decode_entry(got["globalparams"]) and r.u8() == 1
        assert got["levelxpmanager"] == dict(entries)["levelxpmanager"]
        r = R(a.call(42, 1, u32(1, 0))); r.u32(); mine = r.u32()
        assert match("reset=1") == (200, settings(bots=0) + standard) and mark() == standard and values() == was and saved() == ""
        assert match(rule("idle", 20) + "&" + rule("credits", 50))[0] == 200 and saved() == "idle 20\ncredits 50\n", saved()
        srv.stdin.write(b"rule reset idle 5\nbonus credits 1.5\nrules idle\nrule idle\nrule nonsense 5\nrule idle 9999\n"); srv.stdin.flush()
        for _ in range(50):
            if saved() == "idle 5\ncredits 150\n": break
            time.sleep(0.1)
        assert match(rule("credits", "std")) == (200, settings(bots=0) + mark()) and saved() == "idle 5\n" and now("idle")[0] == "5"
        for n in (2, 1):
            t = match("bots=%d" % n)[1]
            assert "match_bots %d\n" % n in t and t.count("bot_options ") == n, t
        # One bot's own settings, one more bot, and one less
        bot = t.split("bot_options ")[1].split("\n")[0].split()
        assert bot[1:4] == ["0", "1", "1"] and bot[5:] == "50 50 50 75 50 50 30 50".split(), t
        t = match("bot=%s&stealth=5&attack=0&set=2" % bot[0])[1]
        assert "bot_options %s 1 3 0 2 50 5 50 75 50 50 30 50\n" % bot[0] in t and settings(bots=1) in t, t
        assert "bot_options %s 1 3 0 2 90 5 50 75 50 50 30 50\n" % bot[0] in match("bot=%s&notice=90" % bot[0])[1]
        assert "bot_options %s 0 1 1 2 50 50 50 75 50 50 30 50\n" % bot[0] in match("bot=%s&own=0" % bot[0])[1]
        t = match("add=1")[1]
        assert "match_bots 2\n" in t and t.count("bot_options ") == 2, t
        t = match("bot=%s&remove=1" % bot[0])[1]
        assert "match_bots 1\n" in t and "bot_options %s " % bot[0] not in t, t
        assert "match_bots 0\n" in match("bots=0")[1]
        a.call(42, 23, u32(1, mine))
        # Teleports: bots near the host, and a player, whose game picks it up with the profile
        assert match("bring=1")[0] == 200 and match("bring=2")[0] == 400
        assert "teleport " not in profile("name=Alice")[1]
        srv.stdin.write(b"tp nobody 1 2 3\ntp Alice 1 x 3\ntp Alice lantern 1\ntp Alice 62.9 -121.8 0.5\n"); srv.stdin.flush()
        for _ in range(50):
            t = profile("name=Alice")[1]
            if "teleport " in t: break
            time.sleep(0.1)
        assert re.search(r"^teleport \d+ 62\.90 -121\.80 0\.50$", t, re.M), t
        # A game on this PC shows the server where its map files are; only maps not known yet are read
        game = os.path.join(work, "a game"); os.makedirs(os.path.join(game, "multi"))
        open(os.path.join(game, "multi", "DataPC_Menu.forge"), "wb").write(b"scimitar, but no map")
        ask = "name=Alice&folder=" + urllib.parse.quote(os.path.join(game, "multi"))
        assert profile(ask, what="maps") == (200, "ok reading\n")
        for _ in range(50):
            t = profile(ask, what="maps")[1]
            if "missing" in t: break
            time.sleep(0.1)
        assert t == "ok nothing missing\n", t
        assert profile(ask, console=False, what="maps")[0] == 403 and profile("name=Alice&folder=/nowhere", what="maps")[0] == 400
        # Level and prestige are XP: 9000 XP is the last level here, each further 9000 a prestige
        t = profile("name=Alice&level=3")[1]
        assert "xp 3000\nlevel 3\nprestige -1\n" in t and "level 3, prestige 0" in t, t
        t = profile("name=Alice&prestige=2")[1]
        assert "xp 27000\nlevel 4\nprestige 2\n" in t and "level 4, prestige 2" in t, t
        t = profile("name=Alice&prestige=0")[1]
        assert "xp 9000\nlevel 4\nprestige -1\n" in t and "level 4, prestige 0" in t, t
        # The chase breakers of Alice's match, as her game lists them for the bots
        assert profile("name=Alice&world=426a884&list=68d78f51,15.50,24.70,0.00;6193943d,24,32.9,0", what="breakers") == (200, "ok 2\n")
        assert profile("name=Alice&world=426a884&list=nonsense", what="breakers")[0] == 400
        assert profile("name=Nobody&world=1&list=1,2,3,4", what="breakers")[0] == 403
        # What the game's own menu page sends: all three at once
        t = profile("name=Alice&level=4&prestige=1&credits=700")[1]
        assert "level 4\nprestige 1\ncredits 700\n" in t, t
        t = profile("name=Alice&level=2&prestige=0&credits=700")[1]
        assert "level 2\nprestige -1\ncredits 700\n" in t, t
        assert profile("name=Alice&level=5")[0] == 400 and profile("name=Alice&prestige=100")[0] == 400
        # The rules and the bots' settings outlast the server
        assert match("difficulty=2&attack=0&near=40")[0] == 200 and "bot options %s set Trapper\n" % bot[0] in saved(), saved()
        srv.terminate(); srv.communicate(timeout=5)
        srv = subprocess.Popen([exe, "-c", os.path.join(work, "acr.ini")], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, cwd=work)
        time.sleep(0.5)
        r = R(Player("127.0.0.1", "Alice", "pw1", 18080).call(113, 7, u32(0, 50) + s_str("gamesettings_c18634_V*.cxb"))); r.u32()
        assert r.str().startswith("gamesettings_c16233_r")
        t = profile("name=Alice")[1]
        assert settings(difficulty=2, attack=0, near=40, **hard) in t and now("idle")[0] == "5", t
        ok = True
        print("integration test passed")
    finally:
        srv.terminate()
        out = srv.communicate(timeout=5)[0].decode(errors="replace")
        if not ok:
            print(out)
    sys.exit(0 if ok else 1)

if __name__ == "__main__":
    main()
