#!/usr/bin/env python3
"""Runs the server's bots against the scripted host (bot_peer_fakehost.py) and compares everything they send with
what real players sent in the recordings (match_messages.py, match_profile.json).

  bot_match_test.py <acr-dedicated>      about 45 s; exit code 1 when a bot does something a real player didn't
"""
import os
import re
import subprocess
import sys
import tempfile
import threading
import time

import match_messages as mm

HERE = os.path.dirname(os.path.abspath(__file__))
# name: (scripted host's settings, moments that must have been seen)
RUNS = {
    "killed": ({"HUNT": "1"}, {"join", "spawn", "killed", "respawn", "leave"}),
    "killed, by the host's verdict": ({"VERDICT": "1"}, {"join", "spawn", "killed", "respawn", "leave"}),
    "killed, then called off": ({"REFUSE": "1"}, {"join", "spawn", "killed", "refused", "leave"}),
    "stunned": ({"STUN": "1", "NOKILL": "1"}, {"join", "spawn", "stunned", "leave"}),
    "chased": ({"CHASE": "1", "NOKILL": "1", "RESYNC": "1", "TAKEN": "42", "SWAP": "48"}, {"join", "spawn", "leave"}),
}


def run(server, tmp, n, env, out):
    port, ports = 17960 + n, 22300 + 10 * n
    folder = os.path.join(tmp, str(n))
    os.makedirs(folder)
    with open(os.path.join(folder, "t.ini"), "w") as f:
        f.write("data_dir = data\nauth_port = %d\nsecure_port = %d\nhttp_port = 0\nnat_port1 = %d\nnat_port2 = %d\n"
                "relay_slots = 0\npublic_ip = 127.0.0.1\n" % tuple(ports + i for i in range(4)))
    dump = os.path.join(folder, "dump.txt")
    with open(os.path.join(folder, "host.txt"), "w") as host_out, open(os.path.join(folder, "server.txt"), "w") as srv_out:
        host = subprocess.Popen([sys.executable, os.path.join(HERE, "bot_peer_fakehost.py"), str(port), "42"],
                                env={**os.environ, **env, "DUMP": dump}, stdout=host_out, stderr=subprocess.STDOUT)
        srv = subprocess.Popen([server, "-c", "t.ini"], cwd=folder, stdin=subprocess.PIPE, stdout=srv_out,
                               stderr=subprocess.STDOUT, text=True)
        try:
            for wait, line in ((1, "bot host 127.0.0.1:%d" % port), (0, "bot join 1"), (36, "bot leave"), (3, "")):
                time.sleep(wait)
                if line:
                    srv.stdin.write(line + "\n")
                    srv.stdin.flush()
        finally:
            srv.kill()
            host.wait(timeout=20)
    out[n] = mm.read_log(dump)


def broken_copies(log):
    """The log with one mistake put in at a time: the check has to notice each of them."""
    def change(pick, edit):
        return [(ms, who, edit(m) if who == "R" and pick(m) else m) for ms, who, m in log]

    def drop(pick):
        return [e for e in log if not (e[1] == "R" and pick(e[2]))]

    def rmc(n):
        return lambda m: m[0] == 10 and mm.u16(m, 15) == n

    yield "another player named as the victim", change(rmc(28), lambda m: m[:22] + bytes([m[22], 0, 0]) + m[25:])
    yield "another station's index", change(rmc(18), lambda m: m[:18] + b"\x03" + m[19:])
    yield "wrong flags", change(rmc(17), lambda m: m[:3] + b"\x07\x08" + m[5:])
    yield "a byte too many", change(rmc(41), lambda m: m + b"\0")
    yield "no kill notice", drop(rmc(28))
    yield "no respawn request", drop(lambda m: rmc(122)(m) and m[29] == 5)
    yield "respawn request too early", [(ms - 6000 if who == "R" and rmc(122)(m) and m[29] == 5 else ms, who, m) for ms, who, m in log]


def main():
    server = os.path.abspath(sys.argv[1])
    with open(mm.PROFILE) as f:
        profile = mm.json.load(f)
    logs, failed = {}, False
    with tempfile.TemporaryDirectory() as tmp:
        threads = [threading.Thread(target=run, args=(server, tmp, n, env, logs)) for n, (env, _) in enumerate(RUNS.values())]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        for n, (name, (env, wanted)) in enumerate(RUNS.items()):
            log = logs.get(n, [])
            problems, notes = mm.check(log, 2, profile)
            seen = {m for m in wanted if re.search(r"\b%s x" % m, notes[0])}
            if "refused" in wanted and any(who == "R" and m[0] == 10 and mm.u16(m, 15) == 28 for _, who, m in log):
                problems["died although the host called the kill off"] = 1
            if "TAKEN" in env:
                # The host's player has the bot's first choice, and the host swaps the second: the bot
                # has to pick another one, then show the one it was given.
                picks = [m[21] for _, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 102]
                cards = [(m[7] & 0x3f) << 2 | m[8] >> 6 for _, who, m in log
                         if who == "R" and m[0] == 2 and len(m) == 73 and m[5] == 2 and m[6] == 0x84]
                if len(picks) != 1 or picks[0] == int(env["TAKEN"], 16):
                    problems["picked a character the host's player has: %s" % picks] = 1
                if not cards or cards[-1] != int(env["SWAP"], 16):
                    problems["shows another character than the host gave it: %s" % cards] = 1
            print("%s: %d messages, %s" % (name, len(log), notes[0]))
            for p, count in problems.items():
                print("  PROBLEM %s (x%d)" % (p, count))
            if wanted - seen:
                print("  PROBLEM never happened: " + ", ".join(sorted(wanted - seen)))
            if problems or wanted - seen:
                failed = True
                for part in ("host.txt", "server.txt"):
                    with open(os.path.join(tmp, str(n), part), errors="replace") as f:
                        print("  --- %s\n%s" % (part, "".join(f.readlines()[-25:])))
    if not failed:
        for mistake, log in broken_copies(logs[0]):
            if not mm.check(log, 2, profile)[0]:
                print("PROBLEM the check didn't notice: " + mistake)
                failed = True
    print("FAILED" if failed else "bots match the recorded players")
    return failed


if __name__ == "__main__":
    sys.exit(main())
