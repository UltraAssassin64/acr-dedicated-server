#!/usr/bin/env python3
"""Runs the server's bots against the scripted host (bot_peer_fakehost.py) and compares everything they send with
what real players sent in the recordings (match_messages.py, match_profile.json).

  bot_match_test.py <acr-dedicated>      about 45 s; exit code 1 when a bot does something a real player didn't
"""
import math
import os
import re
import struct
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
    "killed by two at the same moment": ({"RIVALS": "1"}, {"join", "spawn", "killed", "respawn", "leave"}),
    "killed by two, the first one refused": ({"RIVALS": "2"}, {"join", "spawn", "killed", "respawn", "leave"}),
    "nobody's hits on it count": ({"RIVALS": "3"}, {"join", "spawn", "killed", "respawn", "leave"}),
    "a crowd handed over at once": ({"CROWD": "30"}, {"join", "spawn", "killed", "respawn", "leave"}),
    "stunned": ({"STUN": "1", "NOKILL": "1"}, {"join", "spawn", "stunned", "leave"}),
    "kills a target that fights back": ({"FIGHT": "kill", "CONTEST": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "stunned, then helped up": ({"STUN": "1", "REVIVE": "1", "NOKILL": "1"}, {"join", "spawn", "stunned", "leave"}),
    "helps a stunned teammate up": ({"TEAM": "mate", "HELP": "1", "MAP": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "walks along with a group of civilians": ({"GROUP": "1", "STEALTH": "100", "MAP": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "keeps the crowd it is lent and walks it on": ({"GROUP": "1", "LENT": "1", "STEALTH": "100", "MAP": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "walks round civilians to its target": ({"FIGHT": "kill", "CIVILIANS": "1", "HOST_AT": "0,0,0", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "jumps down on its target": ({"FIGHT": "kill", "DROP": "1", "SAVED": "roof", "BREAKERS": "none", "HOST_AT": "11,5,0", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "goes up a roof and jumps down on its target": ({"FIGHT": "kill", "ABOVE": "1", "BUILDING": "above", "HOST_AT": "8,0,0", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "hacked by its target": ({"STUN": "hack", "NOKILL": "1"}, {"join", "spawn", "killed", "respawn", "leave"}),
    "chased": ({"CHASE": "1", "NOKILL": "1", "RESYNC": "1", "TAKEN": "42", "SWAP": "48"}, {"join", "spawn", "leave"}),
    "gets a loss streak, and spends it on a kill": ({"FIGHT": "kill", "STREAK": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "kills its target": ({"FIGHT": "kill", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "picks one of several targets": ({"FIGHT": "kill", "MANY": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "kills another player, not the host": ({"FIGHT": "kill", "SECOND": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "killed, and its body finished": ({"FINISHED": "1"}, {"join", "spawn", "killed", "respawn", "leave"}),
    "finishes a target somebody else killed": ({"FIGHT": "kill", "MANY": "1", "FINISH": "1", "HOST_AT": "50,50,0", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "leaves a body it killed itself": ({"FIGHT": "kill", "MANY": "1", "FINISH": "own", "HOST_AT": "50,50,0", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "rushes its target when it takes no care": ({"FIGHT": "kill", "STEALTH": "0", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "runs up a wall to a target on the roof": ({"FIGHT": "kill", "BUILDING": "house", "HOST_AT": "0,0,3.1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "climbs a high wall from hold to hold": ({"FIGHT": "kill", "BUILDING": "tower", "HOST_AT": "0,0,8", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "is teleported near the host": ({"MAP": "1", "BRING": "1", "HOST_AT": "-40,-40,0", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "takes a lift to a roof": ({"FIGHT": "kill", "BUILDING": "lift", "HOST_AT": "0,0,8", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "takes a tall lift to a roof": ({"FIGHT": "kill", "BUILDING": "tall", "HOST_AT": "0,0,11", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "leaps from a roof into hay": ({"FIGHT": "kill", "BUILDING": "hay", "HOST_AT": "20,0,0", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "climbs along an edge to where it goes on up": ({"FIGHT": "kill", "BUILDING": "side", "HOST_AT": "0,0,8", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "climbs down from a roof and drops": ({"FIGHT": "kill", "BUILDING": "down", "HOST_AT": "20,0,0", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "swings round a corner lantern": ({"FIGHT": "kill", "BUILDING": "turn", "HOST_AT": "2,24,0", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "runs over a rope": ({"FIGHT": "kill", "BUILDING": "rope", "HOST_AT": "22,0,0", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "swings on a pole": ({"FIGHT": "kill", "BUILDING": "pole", "HOST_AT": "16,0,0", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "jumps far past a corner lantern": ({"FIGHT": "kill", "BUILDING": "far", "HOST_AT": "7,26,0", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "leaps up a wall twice in a row": ({"FIGHT": "kill", "BUILDING": "leaps", "HOST_AT": "0,0,8", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "leaps up a wall": ({"FIGHT": "kill", "BUILDING": "leap", "HOST_AT": "0,0,8", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "finds the way round walls": ({"FIGHT": "kill", "BUILDING": "walls", "HOST_AT": "0,0,0", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "climbs to a target on a roof": ({"FIGHT": "kill", "CLIMB": "1", "HOST_AT": "24,4,4", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "repeats a climb it saw": ({"CLIMBER": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "repeats a climb saved in an earlier match": ({"BREAKERS": "none", "SAVED": "1", "HOST_AT": "5,-10,0", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "kills a target it saw hide": ({"FIGHT": "kill", "HIDE": "saw", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "searches for a hidden target": ({"FIGHT": "kill", "HIDE": "lost", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "hides from its pursuer": ({"CHASE": "1", "TUCK": "1", "HOST_AT": "-55,0,0", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "closes chase breakers behind it": ({"CHASE": "1", "BREAKERS": "run", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "stops at chase breakers the host closed": ({"FIGHT": "kill", "BREAKERS": "shut", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "stuns a pursuer that runs at it": ({"FIGHT": "stun", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "stops at closed gates whose width the map tells": ({"FIGHT": "kill", "BREAKERS": "shut", "GATES": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "closes gates whose width the map tells": ({"CHASE": "1", "BREAKERS": "run", "GATES": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "shuts chase breakers with an ability": ({"FIGHT": "kill", "RUNNER": "1", "BREAKERS": "run", "SET": "gatekeeper", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "stops at chase breakers shut with an ability": ({"FIGHT": "kill", "BREAKERS": "shut", "CLOSURE": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "kills a target on a ledge from the wall": ({"FIGHT": "kill", "LEDGE": "1", "SAVED": "ledge", "HOST_AT": "8,5,3", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "teleports away from its pursuer": ({"FIGHT": "stun", "SET": "ghost", "KEEP": "10", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "disguises itself and leaves a tripwire bomb": ({"FIGHT": "stun", "SET": "trapper", "KEEP": "9", "TAKEN": "42", "SWAP": "48", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "throws knives at a target that runs": ({"FIGHT": "kill", "RUNNER": "1", "SET": "escape", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "poisons its target": ({"FIGHT": "kill", "SET": "poisoner", "MGR": "0x07800002", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "shoots its target with the hidden gun": ({"FIGHT": "kill", "SET": "marksman", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "mutes its pursuer": ({"FIGHT": "stun", "SET": "silencer", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "sends a decoy to its pursuer": ({"FIGHT": "stun", "SET": "illusionist", "CIVILIANS": "grid", "KEEP": "10", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "sends a bodyguard at its pursuer": ({"FIGHT": "stun", "SET": "guarded", "CIVILIANS": "grid", "KEEP": "10", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "charges at its target": ({"FIGHT": "kill", "SET": "vanguard", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "charges at its target and misses": ({"FIGHT": "kill", "SET": "vanguard", "DODGE": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "runs after its target's decoy first": ({"FIGHT": "kill", "DECOYED": "1", "SET": "beginner", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "muted, can't kill until it is over": ({"FIGHT": "kill", "MUTED": "1", "SET": "beginner", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "muted for less long with the Resilience perk": ({"FIGHT": "kill", "MUTED": "1", "SET": "runner", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "poisoned, dies later": ({"POISON": "1", "NOKILL": "1"}, {"join", "spawn", "killed", "respawn", "leave"}),
    "throws a smoke bomb at its pursuer": ({"FIGHT": "stun", "SET": "disruptor", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "hit by knives, a smoke bomb and a tripwire bomb": ({"USED": "1", "SET": "beginner", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "appears where the host says": ({"MAP": "1", "NOKILL": "1", "SPAWNAT": "21 -17 0", "HOST_AT": "8,0,0"}, {"join", "spawn", "leave"}),
    "starts on its own side when the host says the other": ({"TEAM": "1", "MAP": "1", "NOKILL": "1", "SIDES": "1", "SPAWNAT": "20 17 0"}, {"join", "spawn", "leave"}),
    "goes through a team lobby and two rounds": ({"TEAM": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "picks its team before its character in the next match": ({"REMATCH": "team", "NOKILL": "1"}, {"join", "spawn"}),
    "goes on to the next match with the host": ({"REMATCH": "1", "NOKILL": "1"}, {"join", "spawn"}),
    "finds a target by itself in Assassinate": ({"FIGHT": "kill", "RUNNER": "1", "ASSASSIN": "1", "SET": "beginner", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "looks for its target without a compass, inside the walls of Deathmatch": ({"FIGHT": "kill", "RUNNER": "1", "NOCOMPASS": "1", "SET": "beginner", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "wears the Count once corrupted, and its own character in the next round": ({"CORRUPT": "1"}, {"join", "spawn", "killed", "respawn", "leave"}),
    "kills both VIPs": ({"TEAM": "1", "ESCORT": "kill", "MAP": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "walks with a VIP of its team": ({"TEAM": "1", "ESCORT": "guard", "MAP": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "opens one chest after the other": ({"TEAM": "1", "CHESTS": "1", "MAP": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "takes the artifact that all are after and holds it": ({"PRIZE": "1", "MAP": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "sends its dropped artifact home, then steals the enemy's": ({"TEAM": "1", "ARTIFACT": "dropped", "MAP": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "steals the enemy's artifact and takes it home": ({"TEAM": "1", "ARTIFACT": "1", "MAP": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "takes the artifact to a circle beside the navmesh": ({"TEAM": "1", "ARTIFACT": "offmesh", "MAP": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "wears the character of its team": ({"TEAM": "mate", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "focus: at once after the real player among several": ({"FIGHT": "kill", "MANY": "1", "FOCUS": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "focus: stuns even a well hidden pursuer": ({"FIGHT": "calm", "FOCUS": "1", "NOKILL": "1"}, {"join", "spawn", "leave"}),
    "leaves a well hidden pursuer alone": ({"FIGHT": "calm", "NOKILL": "1"}, {"join", "spawn", "leave"}),
}


def flat_map(path, size=30, step=4.0):
    """A navmesh dump of an empty square around 0, 0 with a roof at 24, 4 that only a climb leads to."""
    n = size + 1
    with open(path, "w") as f:
        f.write("# acr navmesh dump v1 (made up)\nmgr 0 id 1 meshes 1\nmesh 0 verts %d tris %d\n" % (n * n, 2 * size * size))
        for i in range(n * n):
            f.write("v %.3f %.3f 0.000 0\n" % ((i % n - size / 2) * step, (i // n - size / 2) * step))
        f.write("t 0\n" * (2 * size * size))
        for y in range(size):
            for x in range(size):
                a = y * n + x
                f.write("i %d %d %d %d %d %d\n" % (a, a + 1, a + n + 1, a, a + n + 1, a + n))
        f.write("mesh 1 verts 4 tris 2\nv 20 0 4 0\nv 28 0 4 0\nv 28 8 4 0\nv 20 8 4 0\nt 0\nt 0\ni 0 1 2 0 2 3\n")
        ground = 2 * (int(size / 2 - 4 / step) * size + int(size / 2 + 24 / step))
        f.write("link 0 0 e8 " + struct.pack("<6H", ground, 0, 1, 0, 1, 1).hex() + "\n")


TOWER, LEAP, LEAPS, DOWN = (4.2, 5.4, 6.6, 7.9), (4.2, 6.9, 8.0), (3.6, 6.0, 8.0), (8.0, 6.8, 5.5)


def add_building(path, kind):
    """What a map read from the game's files has: solid parts (the .walls file), our own roofs and the ways up to them.
    house: 12 x 12 m around 0, 0 and 3.1 m high, with a way up in the middle of each side. tower: the same, 8 m high with
    holds at TOWER's heights. side: the same, 1.5 m along the second one. down: a way down only, at DOWN's heights.
    turn, far: a lantern at a corner with a beam on both sides, and the way down round it or past it. hay: a beam to leap from into hay. leap, leaps: at LEAP's and LEAPS's. lift: no holds, but lifts. tall: the same, 11 m high. walls: four walls 8 m long and
    6 m away from 0, 0, with gaps at the corners; the navmesh doesn't know about them."""
    corners = [(x, y, z) for z in (0, 1) for y in (-1, 1) for x in (-1, 1)]
    sides = [0, 1, 5, 0, 5, 4, 1, 3, 7, 1, 7, 5, 3, 2, 6, 3, 6, 7, 2, 0, 4, 2, 4, 6, 4, 5, 7, 4, 7, 6]
    top = 3.1 if kind in ("house", "walls") else 11 if kind == "tall" else 8
    above = kind == "above"  # the tower, and one can jump off it
    kind = {"tall": "lift", "above": "tower"}.get(kind, kind)
    boxes = [(0, 0, 6, 6)] if kind != "walls" else [(6, 0, 0.2, 4), (-6, 0, 0.2, 4), (0, 6, 4, 0.2), (0, -6, 4, 0.2)]
    with open(path[:-4] + ".walls", "w") as f:
        for i, (_, _, w, h) in enumerate(boxes):
            f.write("shape %d box 8 10 %s %s\n" % (i, " ".join("%d %d %d" % (x * w * 100, y * h * 100, z * top * 100) for x, y, z in corners), " ".join(map(str, sides))))
        for i, (x, y, _, _) in enumerate(boxes):
            f.write("solid %d 1 0 0 0 1 0 0 0 1 %g %g 0\n" % (i, x, y))
    with open(path) as f:
        first = f.read().count("t 0\n")
    with open(path, "a") as f:
        f.write("world 84a82604 test\nhay 1 100 100 0 HayStack\n")
        if kind == "walls":
            return
        f.write("mgr 0 id 9999\nmesh 0\n" + "".join("v %d %d %g\n" % (x, y, top) for x, y in ((-6, -6), (6, -6), (6, 6), (-6, 6))) + "t\nt\ni 0 1 2 0 2 3\n")
        f.write("place a63f9092 0 1 0 -1 0 0 0 0 1 1 2 3\n")  # turned by 90 degrees
        if kind == "hay":  # a beam at the east side, a cart 5 m ahead of its end and a little to the side: the only way down
            tri = lambda x, y: 2 * (int((y + 60) // 4) * 30 + int((x + 60) // 4)) + ((y + 60) % 4 > (x + 60) % 4)
            f.write("hop 6 %d %d 5.6 0 8 14.5 1 0 1 0 a47f6e75 12.5 1 0 0 -1 6 0 8\n" % (first + 0, tri(14.5, 1)))
            return
        if kind == "rope":  # from the east side of the roof to the ground 14 m on: the only way down
            tri = lambda x, y: 2 * (int((y + 60) // 4) * 30 + int((x + 60) // 4)) + ((y + 60) % 4 > (x + 60) % 4)
            f.write("hop 11 %d %d 5.6 0.5 8 18.5 0.5 0 1 0 b40b1114 12 0.5 7 0 -1%s\n" % (first, tri(18.5, 0.5), "".join(
                " 1 0 %g 0.5 %g 1 0 0 0" % p for p in ((6, 8), (7, 7.8), (9, 6), (12, 4), (15, 2), (17, 0.5), (18, 0.1)))))
            return
        if kind == "pole":  # sticks out from the north 3.5 m past the roof's east side, 9 m up: the only way down
            tri = lambda x, y: 2 * (int((y + 60) // 4) * 30 + int((x + 60) // 4)) + ((y + 60) % 4 > (x + 60) % 4)
            f.write("hop 10 %d %d 5.6 0.5 8 14.5 0.5 0 1 0 97f07fba 9 1.7 9 0 -1\n" % (first, tri(14.5, 0.5)))
            return
        if kind in ("turn", "far"):
            tri = lambda x, y: 2 * (int((y + 60) // 4) * 30 + int((x + 60) // 4)) + ((y + 60) % 4 > (x + 60) % 4)
            x, y = (2.5, 10) if kind == "turn" else (7, 17.7)
            f.write("hop %d %d %d 5.5 1 8 %g %g 0 0 1 06c5ada4 6 6 9 0.70711 0.70711 1 0 7 2.35 5.3 0 1 1 1 1 0 7 2.5 5.3 0 1 1 1%s\n" % (
                8 if kind == "turn" else 9, first, tri(x, y), x, y, " 1 0 2.5 7 5.3 -1 0 1 1" if kind == "turn" else ""))
            return
        for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            fx, fy, tx, ty = -6.5 * dx, -6.5 * dy, -5.6 * dx, -5.6 * dy
            x, y = int((fx + 60) // 4), int((fy + 60) // 4)
            ground = 2 * (y * 30 + x) + ((fy + 60) % 4 > (fx + 60) % 4)
            roof = first + (ty > tx)
            grabs, last = "", 0
            if kind == "down":
                grabs = "".join(" %d 0 %g %g %g %d %d 0.3 0.3" % (k > 0, -6 * dx, -6 * dy, z, dx, dy) for k, z in enumerate(DOWN))
                f.write("hop 7 %d %d %g %g 8 %g %g 0 %d %d%s\n" % (roof, ground, tx, ty, -6.9 * dx, -6.9 * dy, dx, dy, grabs))
                continue
            sx = sy = 0
            for z in {"tower": TOWER, "leap": LEAP, "leaps": LEAPS, "side": TOWER}.get(kind, ()):
                grabs += " %d 0 %g %g %g %d %d 0.3 0.3" % (0 if not last else 2 if z - last > 1.4 else 1, -6 * dx + sx, -6 * dy + sy, z, dx, dy)
                last = z
                if kind == "side" and z == TOWER[1]:
                    sx, sy = -1.5 * dy, 1.5 * dx
                    grabs += " 3 0 %g %g %g %d %d 0.3 0.3" % (-6 * dx + sx, -6 * dy + sy, z, dx, dy)
            tx, ty = tx + sx, ty + sy
            roof = first + (ty > tx)
            if kind == "lift":  # its own first axis along the wall, its second one away from it
                ax, ay = dy * -1, dx
                grabs = " 9fcfe211 %g %g 0 %d %d" % (-6.9 * dx, -6.9 * dy, ax, ay)
                fx, fy = -9.96 * dx, -9.96 * dy
                x, y = int((fx + 60) // 4), int((fy + 60) // 4)
                ground = 2 * (y * 30 + x) + ((fy + 60) % 4 > (fx + 60) % 4)
            f.write("hop %d %d %d %g %g 0 %g %g %g %d %d%s\n" % (5 if kind == "lift" else 4 if grabs else 1, ground, roof, fx, fy, tx, ty, top, dx, dy, grabs))
            if not grabs or above:
                f.write("hop 2 %d %d %g %g %g %g %g 0 0 0\n" % (roof, ground, tx, ty, top, fx, fy))


def check_building(log, env):
    """Nobody goes through a wall, and up on the roof only by the wall."""
    out, last, up = {}, None, False
    for ms, who, m in log:
        if who == "R" and m[0] == 10 and mm.u16(m, 15) == 22:
            up = True
        if who != "R" or m[0] != 2 or mm.u32(m, 1) >> 22 != 23 or m[5] != 1:
            continue
        p = mm.position(m[6:])
        if not p or p == (0, 0):  # before it has a body
            continue
        (x, y), z = p, ((int.from_bytes((int.from_bytes(m[6:13], "big") >> 6 & 0xFFFF).to_bytes(2, "big"), "little") & 0x7FFF) - 1) / 100
        if env["BUILDING"] != "walls":
            if max(abs(x), abs(y)) < 5.7 and z < 2.9 and not up and env["BUILDING"] not in ("lift", "tall", "hay", "down", "turn", "far", "pole", "rope") or up and max(abs(x), abs(y)) < 5.4 and z < (2.9 if env["BUILDING"] == "house" else 7.8):
                out["inside the house at %.1f %.1f %.1f" % (x, y, z)] = 1
        elif last and any((a[0] > 6) != (b[0] > 6) and abs(a[1]) < 3.9 and abs(b[1]) < 3.9 and abs(a[0] - b[0]) < 2 for a, b in (
                (last, (x, y)), ((-last[0], last[1]), (-x, y)), ((last[1], last[0]), (y, x)), ((-last[1], last[0]), (-y, x)))):
            out["through a wall at %.1f %.1f" % (x, y)] = 1
        last = (x, y)
    if env["BUILDING"] == "hay":
        steps = [(ms, m[17:]) for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 21]
        off = next((i for i, (_, a) in enumerate(steps) if a[12:17].hex() == "0a29020767"), 0)
        got = [(a[4:7].hex(), a[12:14].hex(), round((ms - steps[off][0]) / 100)) for ms, a in steps[max(0, off - 2):off + 5]]
        want = [("2e0001", "0434", -14), ("090002", "0a29", -11), ("730003", "0a29", 0), ("370001", "060b", 16), ("080000", "1802", 24), ("1d0001", "180f", 30), ("080000", "1811", 35)]
        if len(got) != 7 or any(g[:2] != w[:2] or abs(g[2] - w[2]) > (1 if i < 5 else 7) for i, (g, w) in enumerate(zip(got, want))):
            out["a leap of faith goes differently: %s" % got] = 1
        return out
    if env["BUILDING"] == "rope":
        steps = [(ms, m[17:]) for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 21]
        off = next((i for i, (_, a) in enumerate(steps) if a[12:19].hex() == "04340723000214"), 0)
        got = [(a[12:16].hex(), round((ms - steps[off][0]) / 100)) for ms, a in steps[off:off + 3]]
        if len(got) != 3 or [g[0] for g in got] != ["04340723", "0a2901", "0a0b3503"] or abs(got[1][1] - 2) > 1 or abs(got[2][1] - 32) > 2:
            out["a rope goes differently: %s" % got] = 1
        return out
    if env["BUILDING"] == "pole":
        steps = [(ms, m[17:]) for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) in (21, 22)]
        off = next((i for i, (_, a) in enumerate(steps) if a[12:16].hex() == "04470261"), 0)
        got = [((a[13:17] if len(a) > 25 and a[13:17].hex() in ("10659202", "600c3e02") else a[12:16]).hex(), round((ms - steps[off][0]) / 100)) for ms, a in steps[off:off + 5]]
        want = [("04470261", 0), ("10659202", 6), ("600c3e02", 8), ("07300f60", 8), ("060a0e08", 21)]
        if len(got) != 5 or any(g[0] != w[0] or abs(g[1] - w[1]) > 2 for g, w in zip(got, want)):
            out["a pole swing goes differently: %s" % got] = 1
        return out
    if env["BUILDING"] in ("turn", "far"):
        # Recorded: the same, from the grab on.
        steps = [(ms, m[17:]) for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 21]
        off = next((i for i, (_, a) in enumerate(steps) if "0767000515" in a[12:20].hex()), 0)
        got = [(a[4:7].hex(), a[12:14].hex(), round((ms - steps[off][0]) / 100)) for ms, a in steps[max(0, off - 2):off + 8]]
        if env["BUILDING"] == "turn":
            want = [("6c0001", "0447", -9), ("500001", "0609", -1), ("720001", "0a07", 0), ("080000", "060d", 7), ("150001", "060d", 15), ("080000", "060e", 19),
                    ("3c0001", "0a0a", 21), ("090002", "0a29", 23), ("730003", "0a29", 27), ("130001", "060a", 38)]
        else:
            want = [("3c0001", "0a0a", -4), ("090002", "0a29", -2), ("730003", "0a29", 0), ("380001", "060c", 7), ("130001", "060a", 24)]
        if [g[:2] for g in got[:len(want)]] != [w[:2] for w in want] or any(abs(g[2] - w[2]) > 2 for g, w in zip(got, want)):
            out["a corner lantern goes differently: %s" % got] = 1
        return out
    if env["BUILDING"] in ("lift", "tall"):
        # Recorded: length, type and state of each step, and its time after the cut.
        steps = [(ms, m[17:]) for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 21]
        cut = next((i for i, (_, a) in enumerate(steps) if a[12:18].hex() == "0a0307070001"), 0)
        got = [(a[4:7].hex(), a[12:14].hex(), round((ms - steps[cut][0]) / 100)) for ms, a in steps[max(0, cut - 2):cut + 5]]
        want = [("6c0001", "0447", -3), ("500001", "0609", 0), ("120001", "0a03", 0), ("080000", "1c01", 6), ("080000", "1c02", 12 if env["BUILDING"] == "tall" else 11), ("080000", "1c03", 21 + (env["BUILDING"] == "tall")), ("130001", "060a", 21 + (env["BUILDING"] == "tall"))]
        loose, top = steps[cut + 2][0] if len(got) == 7 else 0, 11 if env["BUILDING"] == "tall" else 8
        body = [(ms, ((int.from_bytes(m[6:13], "big") >> 6 & 0xFF) << 8 | int.from_bytes(m[6:13], "big") >> 14 & 0xFF) & 0x7FFF) for ms, who, m in log
                if who == "R" and m[0] == 2 and mm.u32(m, 1) >> 22 == 23 and m[5] == 1 and m[6] >> 6 == 3]
        at = next(((z - 1) / 100 for ms, z in body if ms >= loose), 0)
        peak = max(((z - 1) / 100 for ms, z in body if loose <= ms < loose + 850), default=0)
        if len(got) != 7 or any(g[:2] != w[:2] or abs(g[2] - w[2]) > 1 for g, w in zip(got, want)):
            out["a lift goes differently: %s" % got] = 1
        elif any(mm.u32(steps[cut][1], 20) != 0x9fcfe211 or steps[cut - k][1][o:o + 4] != steps[cut][1][20:24] for k, o in ((2, 12 + 54), (1, 12 + 25))):
            out["the lift's id is not where it belongs"] = 1
        elif abs(at - (top - 1.3)) > 0.5 or abs(peak - (top + 1.4)) > 0.4:
            out["a lift lets go at %.1f and goes up to %.1f, with the roof at %d" % (at, peak, top)] = 1
        if [m[6:].hex() for _, who, m in log if who == "R" and m[0] == 2 and m[5] == 2 and m[6] == 0x8B][:2] != ["8b80", "8b00"]:
            out["didn't say it hangs on a lift, then no longer"] = 1
        return out
    moves = [(ms, m[17:]) for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 22]
    names = [a[13:17].hex() for _, a in moves]
    want = {"house": ["44000000", "22410001", "45000000", "c2cf0601"],
            "tower": ["44000000", "22410001", "45000000", "14ec7150", "13ec7150", "f0725fd6", "b48870cc", "b58870cc", "9fa32d01", "af115f03"],
            "side": ["44000000", "22410001", "45000000", "14ec7150", "13ec7150", "f0725fd6", "9fa32d01", "a2a32d01", "a2a32d01", "9fa32d01", "b68e844a", "33281249", "34281249", "b58870cc", "9fa32d01", "af115f03"],
            "down": ["80bde806", "538c2f08", "81bde806", "9fa32d01", "46281249", "47281249", "9fa32d01", "46281249", "47281249", "9fa32d01"],
            "leap": ["44000000", "22410001", "45000000", "14ec7150", "f3eb7150", "f2eb7150", "e8f20601", "ae281249", "af281249", "9fa32d01", "af115f03"],
            "leaps": ["44000000", "22410001", "45000000", "14ec7150", "f3eb7150", "f2eb7150", "e8f20601", "524c9e38", "554c9e38", "e8f20601"]}.get(env["BUILDING"], [])
    if names[:len(want)] != want:
        out["should have climbed the wall as recorded: %s" % names] = 1
    # What a player's climb looks like: how long each move's data is, and the hands on the holds.
    sizes = {"44000000": 43, "22410001": 27, "45000000": 27, "14ec7150": 102, "13ec7150": 89, "f0725fd6": 107, "b48870cc": 107, "b58870cc": 107, "f3eb7150": 69, "524c9e38": 69, "554c9e38": 111,
             "f2eb7150": 111, "e8f20601": 27, "ae281249": 95, "af281249": 43, "9fa32d01": 27, "af115f03": 43, "c5d20601": 45, "c2cf0601": 44, "a2a32d01": 100, "b68e844a": 27, "33281249": 95, "34281249": 43, "46281249": 95, "47281249": 43,
             "80bde806": 43, "538c2f08": 71, "81bde806": 101}
    for name, (_, a) in zip(names, moves):
        if len(a) - 13 != (100 if name == "9fa32d01" and a[20] == 0x7f else 99 if name == "a2a32d01" and a[-1] == 0x0b else sizes.get(name)):
            out["move %s is %d bytes long" % (name, len(a) - 13)] = 1
    holds = {"tower": TOWER, "leap": LEAP, "leaps": LEAPS, "side": TOWER, "down": DOWN}.get(env["BUILDING"], ())
    for name, (_, a) in zip(names, moves):
        at = {"14ec7150": 42, "13ec7150": 42, "f0725fd6": 42, "b48870cc": 42, "b58870cc": 42, "f2eb7150": 42, "f3eb7150": 26, "524c9e38": 26, "554c9e38": 42, "ae281249": 26, "a2a32d01": 42, "33281249": 26, "46281249": 26, "538c2f08": 42, "81bde806": 42}.get(name) if holds else None
        while at and at + 27 <= len(a) and a[13 + at + 13] in (1, 2):
            x, y, z = (v / 100 for v in struct.unpack_from("<3h", a, 13 + at))
            x, y, z = 1 - y, 2 + x, 3 + z  # out of the object's own axes
            if mm.u32(a, 13 + at + 9) != 0xa63f9092 or abs(max(abs(x), abs(y)) - 6) > 0.02 or (a[13 + at + 13] == 1 and min(abs(z - h) for h in holds) > 0.02):
                out["%s: a hand or foot at %.2f %.2f %.2f, off the holds" % (name, x, y, z)] = 1
            at += 14
    return out


def add_gates(path, kind):
    """The rings of chase breakers of bot_peer_fakehost.py, each a gate 3 m wide across the way to the middle."""
    places = [(r, 6.2832 * i / n) for r, n in (((24, 12), (40, 16)) if kind == "run" else ((6, 18),)) for i in range(n)]
    with open(path, "a") as f:
        f.write("world 84a82604 test\n")
        for i, (r, a) in enumerate(places):
            x, y, dx, dy = r * math.cos(a), r * math.sin(a), -1.5 * math.sin(a), 1.5 * math.cos(a)
            f.write("breaker %x %.2f %.2f 0 gate %.2f %.2f %.2f %.2f 3.6\n" % (0x68d78f51 + i * 0x101, x, y, x - dx, y - dy, x + dx, y + dy))


def attacks(log):
    """[(stun?, victim, metres between the two)] of the hits the bot sent."""
    out = []
    for _, who, m in log:
        if who == "R" and m[0] == 10 and mm.u16(m, 15) == 40:
            x, y, _, vx, vy, _ = (v / 100 for v in struct.unpack_from("<6h", m, 17 + 28))
            out.append((bool(m[17 + 23] & 8), mm.u32(m, 17), ((x - vx) ** 2 + (y - vy) ** 2) ** 0.5))
    return out


# Up a wall and down again, as the server writes it after learning.
SAVED_CLIMB = """climb 5.00 5.00 0.00 9.00 5.00 0.00 3.00
say 0 41 010001
at 100 0 5.00 5.00 1.00
say 200 22 %s
at 1000 0 6.00 5.00 3.00
at 2000 1 8.00 5.00 3.00
at 2500 0 9.00 5.00 0.00
say 2500 41 010081
end
""" % ("00" * 13 + "14ec71500000007d00000000000000803f00ffffffff000000000d")


# The same up onto a roof, with a few steps to and fro there.
ROOF_CLIMB = SAVED_CLIMB.replace(" 3.00", " 5.00").replace("at 2500 0 9.00 5.00 0.00", "".join(
    "at %d 1 %.2f 5.00 5.00\n" % (2000 + 200 * i, 8 + 0.1 * i) for i in range(1, 30)) + "at 9000 0 9.00 5.00 0.00").replace("say 2500", "say 9000")

# The same more slowly, past somebody at 8, 5.
LEDGE_CLIMB = SAVED_CLIMB.replace("at 2000", "at 4000").replace(" 2500 ", " 5000 ")


def run(server, tmp, n, env, out):
    # It may have to walk to the climb first; or it waits at a closed breaker and then stands about for a while.
    longer = 25 if env.get("ARTIFACT") in ("dropped", "offmesh") else 12 if "ARTIFACT" in env or env.get("ESCORT") == "kill" or "CLIMBER" in env or "SAVED" in env or "STREAK" in env or "NOCOMPASS" in env or "ABOVE" in env or env.get("BREAKERS") == "shut" else 0
    port, ports = 17960 + n, 22300 + 10 * n
    folder = os.path.join(tmp, str(n))
    os.makedirs(folder)
    with open(os.path.join(folder, "t.ini"), "w") as f:
        f.write("data_dir = data\nauth_port = %d\nsecure_port = %d\nhttp_port = 0\nnat_port1 = %d\nnat_port2 = %d\n"
                "relay_slots = 0\npublic_ip = 127.0.0.1\n" % tuple(ports + i for i in range(4)))
        f.write("bot_near = %d\n" % (20 if "SAVED" in env or "BRING" in env or "ASSASSIN" in env else 40))  # near enough to the climb to get there in time
        if "FIGHT" in env or "BREAKERS" in env or "CLIMBER" in env or "TUCK" in env or "MAP" in env or "BUILDING" in env:
            f.write("bot_attack = on\nbot_navmesh = flat.txt\n")
            f.write("bot_difficulty = breakers=100 climbs=100 hide=%d abilities=%d stealth=%s reaction=%d%s\n" % (
                100 if "TUCK" in env else 0, 100 if "SET" in env else 0, env.get("STEALTH", "50"), 100 if "FINISH" in env or "HELP" in env else 50, " notice=0" if "DECOYED" in env else ""))
            flat_map(os.path.join(folder, "flat.txt"))
            if "SPAWNAT" in env:  # the object the host's answer names (0ef49a0f81)
                with open(os.path.join(folder, "flat.txt"), "a") as f:
                    if "SIDES" in env:
                        f.write("mark flag1 1 -20 -20 0\nmark flag2 2 20 20 0\nspawn 1f34e91d -20 -17 0 0 1\nspawn 1f34e91e -12 -12 0 0 1\nspawn 1f34e920 10 12 0 0 1\nspawn 1f34e91f %s 0 1\n" % env["SPAWNAT"])
                    else:
                        f.write("spawn 1f34e91d %s 0 1\n" % env["SPAWNAT"])
            if "PRIZE" in env:
                with open(os.path.join(folder, "flat.txt"), "a") as f:
                    f.write("mark steal 0f0959a4 -30 -30 0\nmark steal 0f0959a5 12 9 0\n")
            if "NOCOMPASS" in env:  # Deathmatch: 52 x 52 m around 0, 0
                with open(os.path.join(folder, "flat.txt"), "a") as f:
                    f.write("mark dmspawn 1 10 10 0\nmark dmspawn 2 -10 -10 0\n")
                    f.write("".join("wall dm %d %d %d %d 0 30\n" % w for w in ((-26, -26, 26, -26), (26, -26, 26, 26), (26, 26, -26, 26), (-26, 26, -26, -26))))
            if "BUILDING" in env:
                add_building(os.path.join(folder, "flat.txt"), env["BUILDING"])
            if "GATES" in env:
                add_gates(os.path.join(folder, "flat.txt"), env["BREAKERS"])
        else:
            f.write("bot_attack = off\n")
        if "CLIMB" in env:
            f.write("bot_climb = on\n")
    if "TUCK" in env:
        os.makedirs(os.path.join(folder, "data", "spots"))
        with open(os.path.join(folder, "data", "spots", "flat.txt"), "w") as f:
            for i in range(30):
                f.write("spot %d %d 0 0461070700012400%02x000000\n" % (-50 + i % 6 * 20, -30 + i // 6 * 15, i + 1))
    if "SAVED" in env:
        os.makedirs(os.path.join(folder, "data", "climbs"))
        with open(os.path.join(folder, "data", "climbs", "flat.txt"), "w") as f:
            f.write({"roof": ROOF_CLIMB, "ledge": LEDGE_CLIMB}.get(env["SAVED"], SAVED_CLIMB))
    dump = os.path.join(folder, "dump.txt")
    with open(os.path.join(folder, "host.txt"), "w") as host_out, open(os.path.join(folder, "server.txt"), "w") as srv_out:
        host = subprocess.Popen([sys.executable, os.path.join(HERE, "bot_peer_fakehost.py"), str(port), str(42 + longer)],
                                env={**os.environ, **env, "DUMP": dump}, stdout=host_out, stderr=subprocess.STDOUT)
        srv = subprocess.Popen([server, "-c", "t.ini"], cwd=folder, stdin=subprocess.PIPE, stdout=srv_out,
                               stderr=subprocess.STDOUT, text=True)
        try:
            for wait, line in ((1, "bot host 127.0.0.1:%d" % port), (0, "bot set " + env.get("SET", "random")), (0, "bot mode 6" if "ASSASSIN" in env else "bot mode 7" if "ESCORT" in env else "bot mode 16" if "CORRUPT" in env else "bot mode 9" if "NOCOMPASS" in env else "bot mode 14" if "SIDES" in env else ""), (0, "bot focus on" if "FOCUS" in env else ""), (0, "bot join 1"), (24, "bot bring" if "BRING" in env else ""), (12 + longer, "bot leave"), (3, "")):
                time.sleep(wait)
                if line:
                    srv.stdin.write(line + "\n")
                    srv.stdin.flush()
        finally:
            srv.kill()
            host.wait(timeout=20)
    out[n] = mm.read_log(dump)


def check_climb(log):
    """The bot went up, over and down as the player did, with its own numbers and times."""
    def moves(side, player):
        return [(ms, m) for ms, who, m in log if who == side and m[0] == 10 and mm.u16(m, 15) in (21, 22)
                and mm.u32(m, 11) == player]
    told, said = moves("S", 0x05c00001), moves("R", 0x05c00101)
    first = next((i for i, (_, m) in enumerate(said) if mm.u16(m, 15) == 22), None)
    if first is None:
        return {"never repeated the climb": 1}
    said = said[first:first + len(told)]
    state = lambda m: (mm.u16(m, 15), m[17 + (13 if mm.u16(m, 15) == 22 else 12):])
    number = lambda m: m[17 + (12 if mm.u16(m, 15) == 22 else 7)]
    out = {}
    if [state(m) for _, m in told] != [state(m) for _, m in said]:
        out["the climb isn't the same: %s" % [m.hex() for _, m in said]] = 1
    if [number(m) for _, m in said] != [(number(said[0][1]) + i) % 256 for i in range(len(said))]:
        out["the climb's numbers don't go up by one"] = 1
    if any(abs((b[0] - said[0][0]) - (a[0] - told[0][0])) > 350 for a, b in zip(told, said)):
        out["the climb's pace is off"] = 1
    return out


def check_rematch(log):
    """The recorded way into the next match: objects gone, four steps in the session member, a new player that spawns."""
    out = {}
    gone = next((i for i, (_, who, m) in enumerate(log) if who == "S" and m[0] == 2 and m[6:] == b"\xa1\0"), None)
    if gone is None:
        return {"the host never went on": 1}
    said = [(ms, m) for ms, who, m in log[gone:] if who == "R"]
    steps = [m[6:7].hex() for _, m in said if m[0] == 2 and mm.u32(m, 1) >> 22 == 19 and m[5] == 2 and len(m) == 8]
    if steps[:6] != ["a1", "a3", "a0", "a4", "a4", "a0"]:
        out["wrong steps into the next match: %s" % steps] = 1
    if [mm.u32(m, 1) for _, m in said if m[0] == 4][:2] != [0x07000101, 0x05c00101]:
        out["didn't take its old player down"] = 1
    if [mm.u32(m, 1) for _, m in said if m[0] == 18][:2] != [0x05c0010a, 0x0700010a]:
        out["didn't make a new player"] = 1
    calls = [(mm.u16(m, 15), mm.u32(m, 11)) for _, m in said if m[0] == 10 and mm.u16(m, 15) in (102, 122, 123)]
    if calls != [(102, 0x0640000a), (122, 0x0680000a), (123, 0x0680000a)]:
        out["didn't spawn in the next match: %s" % calls] = 1
    if [m[6:].hex() for _, who, m in log if who == "R" and m[0] == 2 and mm.u32(m, 1) == 0x05c00101 and m[5] == 2 and m[6] == 0x86] != ["860000", "868000"]:
        out["didn't vote as the host did"] = 1
    return out


def check_deaths(log):
    """The dead bot lies there in the kill's animation, then lets go of its body so that the others fade it out,
    and only then asks for a new spot, as recorded players do."""
    out = {}
    calls = [(ms, mm.u16(m, 15), m[17:]) for ms, who, m in log if who == "R" and m[0] == 10 and len(m) > 17]
    frames = []  # (ms, in an animation, the kind of data after the position: "11" ground, "1011" a falling body)
    for ms, who, m in log:
        if who == "R" and m[0] == 2 and mm.u32(m, 1) >> 22 == 23 and m[5] == 1 and m[6] >> 6 == 3:
            bits = "".join(format(b, "08b") for b in m[6:])
            frames.append((ms, bits[74] == "1", bits[131 if bits[42] == "1" else 83:][:4]))
    for asked in [ms for ms, method, a in calls if method == 122 and a[12] == 5]:
        died = max((ms for ms, method, _ in calls if method == 28 and ms < asked), default=None)
        if died is None or asked - died > 12000:
            continue
        left = [ms for ms, method, a in calls if method == 41 and a[:3] == b"\1\0\1" and died < ms < asked]
        if len(left) != 1 or not 450 <= asked - left[0] <= 1500:
            out["let go of its body %s ms before the respawn request" % [asked - ms for ms in left]] = 1
            continue
        lying = [f for f in frames if died <= f[0] < left[0] - 150]
        fading = [f for f in frames if left[0] + 150 < f[0] < asked]
        if not any(f[2][0] == "1" for f in lying):
            continue  # killed before it had a body
        if len(lying) < 20 or not all(f[1] and f[2][:2] == "11" for f in lying):
            out["didn't lie still in the kill's animation"] = 1
        if len(fading) < 2 or any(f[1] or f[2] != "1011" for f in fading):
            out["its body can't fade: %s" % fading] = 1
        up = [ms - asked for ms, method, a in calls if method in (27, 41) and asked <= ms < asked + 3000]
        if len(up) < 2 or not 150 <= up[1] - up[0] <= 400:
            out["stood up at %s ms after the respawn request" % up] = 1
    return out


def check_slowed(log):
    """Hit by knives (RMC 30) it stands for 2 s, then limps at up to 1.5 m/s."""
    out = {}
    hits = [ms for ms, who, m in log if who == "S" and m[0] == 10 and len(m) > 17 and mm.u16(m, 15) == 30]
    spots = [(ms, mm.position(m[6:])) for ms, who, m in log if who == "R" and m[0] == 2 and mm.u32(m, 1) >> 22 == 23 and m[5] == 1]
    spots = [(ms, p) for ms, p in spots if p]
    for hit in hits:
        for a, b, most in ((300, 1900, 0.05), (2200, 3300, 1.4)):
            part = [p for ms, p in spots if hit + a <= ms <= hit + b]
            far = sum(((q[0] - p[0]) ** 2 + (q[1] - p[1]) ** 2) ** 0.5 for p, q in zip(part, part[1:]))
            if len(part) < 5 or far > most:
                out["moved %.2f m between %d and %d ms after the knives (%d positions)" % (far, a, b, len(part))] = 1
    return out if hits else {"nobody threw knives": 1}


def check_abilities(log, env):
    """What the bot threw, or what it did when somebody threw something at it."""
    calls = lambda n: [(ms, m[17:]) for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == n]
    clouds = {kind: [ms for ms, who, m in log if who == "R" and m[0] == kind and mm.u32(m, 1) >> 22 == 29] for kind in (18, 4)}
    out = {}
    if "STREAK" in env:
        ids = (2351491837, 2308572795, 3359707201)
        said = [(ms, f["on"]) for ms, a in calls(129) for f in [{n: v for n, _, v in mm.parse_args(129, a)}] if f["ability"] in ids]
        fifth = [ms for ms, who, m in log if who == "S" and m[0] == 10 and mm.u16(m, 15) == 40][4:5]
        kill = [ms for ms, a in calls(40)]
        if [on for _, on in said] != [1, 0] or not fifth or not 0 < said[0][0] - fifth[0] < 700 or not kill or not 0 < said[1][0] - kill[-1] < 2000:
            out["its loss streak went differently: %s, fifth stun %s, kills %s" % (said, fifth, kill)] = 1
    if "SET" in env:
        uses = []
        for ms, a in calls(129):
            f = {name: v for name, _, v in mm.parse_args(129, a)}
            uses.append((ms, f["on"], f["ability"]))
        ons = [(ms, ability) for ms, on, ability in uses if on]
        told = {mm.u32(m, 11) for _, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 129}
        if told - {int(env.get("MGR", "0x07800001"), 0)}:
            out["told the wrong object about its abilities: %s" % sorted(hex(h) for h in told)] = 1
        knives = [ms for ms, ability in ons if ability == 2364408432]
        # A disguise lasts 15 s, Teleport is on for 21.6 s and poison 6.5 s: one used late is still on when the scene ends.
        done = [a for ms, a in ons if ms < log[-1][0] - ({2364408405: 22000, 2308572798: 28000}.get(a, 8000))]
        if any(sum(1 for _, on, ability in uses if not on and ability == a) < done.count(a) for a in done):
            out["didn't say that an ability ended: %s" % uses] = 1
        bombs = [ability for _, ability in ons if ability in (2364408427, 2364408410, 2308572799)]
        lying = bombs.count(2308572799)  # a tripwire bomb nobody walked into is still there at the end
        lying += sum(ms > log[-1][0] - 8000 for ms, ability in ons if ability in (2364408427, 2364408410))  # thrown just before the end
        if len(clouds[18]) != len(bombs) or not len(clouds[18]) - lying <= len(clouds[4]) <= len(clouds[18]):
            out["wrong number of smoke bombs or firecrackers: %s, %s" % (uses, clouds)] = 1
        if env["SET"] == "escape":
            hits = [ms for ms, _ in calls(30)]
            if not knives or len(hits) != len(knives) or not all(300 < h - k < 800 for h, k in zip(hits, knives)):
                out["should have thrown knives that hit: %s, %s" % (uses, hits)] = 1
        elif env["SET"] == "gatekeeper":
            shut = [a.hex() for _, a in calls(129) if a[2:6] == b"\0\0\xa0\x40"]
            if not shut or not calls(128):
                out["should have shut chase breakers: %s" % uses] = 1
        elif env["SET"] == "poisoner":
            hits = [ms for ms, a in calls(40) if a[18] == 0x26 and a[14:18] != b"\0" * 4]
            on = [ms for ms, ability in ons if ability == 2364408417]
            if not on or len(hits) != len(on) or any(abs(a - b) > 200 for a, b in zip(hits, on)):
                out["should have poisoned its target: %s, %s" % (uses, hits)] = 1
            if any(hits[0] < ms < hits[0] + 6500 for ms, _ in calls(40)[:]) if hits else False:
                out["attacked again before the poison worked"] = 1
        elif env["SET"] == "marksman":
            shots = [ms for ms, a in calls(40) if a[18] == 0x25]
            on = [ms for ms, ability in ons if ability == 2364408411]
            steps = [(ms, a[6], a[12:15].hex()) for ms, a in calls(21) if a[12:15].hex() in ("044107", "045427", "040901")]
            if not shots or len(shots) != len(on) or any(not 30 <= b - a <= 200 for a, b in zip(shots, on)):
                out["should have shot its target: %s, %s" % (uses, shots)] = 1
            elif not any([s[1:] for s in steps[i:i + 3]] == [(1, "044107"), (3, "045427"), (5, "040901")] and
                         2500 < steps[i + 1][0] - steps[i][0] < 3000 and 1900 < steps[i + 2][0] - steps[i + 1][0] < 2200 for i in range(len(steps))):
                out["the shot's moves aren't the recorded ones: %s" % steps] = 1
        elif env["SET"] == "silencer":
            hits = [a for _, a in calls(129) if a[14:18] == b"\x9a\x99\x59\x3f"]
            if not hits or any(a[18] != 1 or mm.u32(a, 19) != 0x05c00001 for a in hits):
                out["should have muted its pursuer: %s" % uses] = 1
        elif env["SET"] == "vanguard":
            on = [ms for ms, ability in ons if ability == 2364408419]
            off = [ms for ms, on_, ability in uses if not on_ and ability == 2364408419]
            hits = [ms for ms, a in calls(40) if a[20:24] == b"\x01\x80\x10\x92"]
            ends = [ms for ms, a in calls(21) if a[6] == 0 and a[12:].hex() == "0405"]
            if "DODGE" in env:
                if not on or len(off) < 1 or any(not any(abs(e - o) < 200 for e in ends) for o in off):
                    out["a charge that misses should end with 0405: %s, %s" % (uses, ends)] = 1
            elif not on or not hits or not 0 <= hits[0] - on[0] < 2000 or not off or not 1900 < off[0] - on[0] < 2200:
                out["should have killed its target with a charge: %s, %s" % (uses, hits)] = 1
        elif env["SET"] in ("illusionist", "guarded"):
            sent = [(ms, mm.u32(a, 6)) for ms, a in calls(129) if a[:6].hex() == "08000101c005"]
            told = [(ms, n, mm.u32(m, 11)) for ms, who, m in log if who == "R" and m[0] == 10 and mm.u32(m, 11) >> 22 == 24 for n in [mm.u16(m, 15)] if n in (20, 63)]
            if not sent or any(npc >> 22 != 24 or [n for at, n, to in told if to == npc and abs(at - ms) < 100] != [63, 20] for ms, npc in sent):
                out["should have sent a civilian off as its decoy: %s, %s" % (uses, told)] = 1
        elif "DECOYED" not in env and "MUTED" not in env and "USED" not in env and "ASSASSIN" not in env and "NOCOMPASS" not in env and env["SET"] != "ghost" and not clouds[18]:
            out["threw nothing"] = 1
        if env["SET"] == "trapper":
            faces = [m[7] for _, who, m in log if who == "R" and m[0] == 2 and m[5:7] == b"\x02\x89"]
            if 2308572799 not in [a for _, a in ons] or 2364408405 in done and faces != [0x48, 0x42, 0x48]:
                out["should have left a tripwire bomb, and shown the other player's character and its own again: %s %s" % (uses, faces)] = 1
    if "DECOYED" in env:
        sent = next(ms for ms, who, m in log if who == "S" and m[0] == 18 and mm.u32(m, 1) == 0x060001f0)
        tries = [ms - sent for ms, _ in calls(40)]
        if not tries or tries[0] < 4000:
            out["should have gone after the decoy before it killed its target: %s" % tries] = 1
    if "MUTED" in env:
        said = next((ms for ms, who, m in log if who == "S" and m[0] == 2 and mm.u32(m, 1) == 0x07800001), None)
        tries = [ms for ms, _ in calls(40)]
        perk = env["SET"] == "runner"
        over = 3340 if perk else 4000
        if said is None or any(said + 150 < ms < said + over - 100 for ms in tries) or not any(ms >= said + over - 100 for ms in tries):
            out["should have attacked only once the mute was over: %s, %s" % (said, tries)] = 1
        told = [(ms, a.hex()) for ms, a in calls(49)]
        if [a for _, a in told] != ["80", "00"] or abs(told[1][0] - told[0][0] - over) > 200 or len(calls(34)) != perk:
            out["should have said that it was muted for %d ms: %s, perk %s" % (over, told, calls(34))] = 1
    if "POISON" in env:
        hit = next((ms for ms, who, m in log if who == "S" and m[0] == 10 and mm.u16(m, 15) == 40), 0)
        died = [ms for ms, _ in calls(28)]
        if not died or not 6300 < died[0] - hit < 9500:
            out["should have died 6.5 s after it was poisoned: %s" % [ms - hit for ms in died]] = 1
    if "USED" in env:
        slowed = calls(31)
        if [a.hex() for _, a in slowed] != ["341351e70100c005", "00" * 8] or not 4500 < slowed[1][0] - slowed[0][0] < 5300:
            out["should have been slowed by the knives for 4.8 s: %s" % slowed] = 1
        states = [(ms, m[17 + 13]) for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 21]
        at = {}
        for ms, s in states:
            at.setdefault(s, ms)
        if not {0x19, 0x2b, 0x2c, 0x2d, 0x51, 0x79} <= set(at) or not 2500 < at[0x79] - at[0x51] < 3300:
            out["should have stumbled, then coughed for 3 s: %s" % states] = 1
        if sum(who == "R" and m[0] == 2 and m[5:7] == b"\x02\x86" for _, who, m in log) < 2:
            out["never said that it was in the smoke, or caught by the tripwire bomb"] = 1
    return out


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


def check_drops(log):
    """Over an edge with the leap players use, then down 1 to 2 m further on, where the other games let the body fall."""
    out = {}
    said = [(ms, m[17:]) for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 21]
    spots = [(ms, mm.position(m[6:])) for ms, who, m in log if who == "R" and m[0] == 2 and mm.u32(m, 1) >> 22 == 23 and m[5] == 1]
    spots = [(ms, p) for ms, p in spots if p]
    moves = [(ms, m[6:]) for ms, who, m in log if who == "R" and m[0] == 2 and mm.u32(m, 1) >> 22 == 23 and m[5] == 1]
    for i, (ms, a) in enumerate(said):
        if a[12:16].hex() != "0402362d":
            continue
        # In the air every update says so: the member after the place (and the camera) is 4.
        down = next((t for t, b in said[i + 1:] if b[12:16].hex() == "060a0e08"), ms)
        for t, d in moves:
            bits = "".join("{:08b}".format(b) for b in d[:20])
            o = 82 + (48 if int(bits[42:50], 2) & 0x80 else 0)
            if ms + 60 < t < down - 60 and bits[o + 1:o + 7] != "100100" and bits[o] == "0":
                out["an update in the air doesn't say so: %s" % d.hex()] = 1
        land = next((t for t, b in said[i + 1:i + 2] if b[12:16].hex() == "060a0e08"), None)
        before = [p for t, p in spots if t <= ms]
        after = [p for t, p in spots if land and t >= land]
        if not land or not before or not after:
            continue
        far = ((before[-1][0] - after[0][0]) ** 2 + (before[-1][1] - after[0][1]) ** 2) ** 0.5
        DROPS.append("%.1f m out in %d ms" % (far, land - ms))
        if not 0.9 <= far <= 2.6:
            out["came down %.1f m out from the edge" % far] = 1
    return out


DROPS = []


def check_strides(log):
    """A kill or stun takes the bot into its victim's place; and it never starts, stops or runs faster than a player."""
    out = {}
    spots = [(ms, mm.position(m[6:])) for ms, who, m in log if who == "R" and m[0] == 2 and mm.u32(m, 1) >> 22 == 23 and m[5] == 1]
    spots = [(ms, p) for ms, p in spots if p]
    for ms, who, m in log:
        if who != "R" or m[0] != 10 or len(m) < 57 or mm.u16(m, 15) != 40 or m[17 + 18] not in (0, 1, 6):
            continue
        x, y = (v / 100 for v in struct.unpack_from("<2h", m, 17 + 34))
        near = [((p[0] - x) ** 2 + (p[1] - y) ** 2) ** 0.5 for t, p in spots if ms + 750 <= t <= ms + 1050]
        if near and min(near) > 0.15:
            out["stayed %.2f m away from the victim it attacked" % min(near)] = 1
    asked = [ms for ms, who, m in log if who == "R" and m[0] == 10 and len(m) > 17 and (
        mm.u16(m, 15) == 122 or mm.u16(m, 15) == 27 and m[-1] == 0x80)]  # for a spawn point, or teleported
    for i in range(len(spots) - 5):
        if any(spots[i][0] - 1000 <= ms <= spots[i + 5][0] for ms in asked):
            continue  # it may be only a few steps from where the bot stood
        steps = [((q[0] - p[0]) ** 2 + (q[1] - p[1]) ** 2) ** 0.5 for (_, p), (_, q) in zip(spots[i:i + 5], spots[i + 1:i + 6])]
        ms = spots[i + 5][0] - spots[i][0]
        if 100 <= ms <= 1000 and max(steps) < 5 and sum(steps) > 7 * ms / 1000 + 0.5:  # a step of 5 m: put elsewhere
            out["moved %.1f m in %d ms from %s: %s" % (sum(steps), ms, spots[i][1], ["%.1f" % x for x in steps])] = 1
    return out


def check_new_moves(log, env):
    """Helping up and being helped, a jump onto the target, and the way round people who stand about."""
    out = {}
    calls = lambda n: [(ms, m[17:]) for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == n]
    spots = [(ms, mm.position(m[6:])) for ms, who, m in log if who == "R" and m[0] == 2 and mm.u32(m, 1) >> 22 == 23 and m[5] == 1]
    spots = [(ms, p) for ms, p in spots if p]
    if "REVIVE" in env:
        hit = next(ms for ms, who, m in log if who == "S" and m[0] == 10 and mm.u16(m, 15) == 40)
        up = [ms - hit for ms, a in calls(41) if a == b"\x01\0\0" and ms > hit]
        if not up or not 3000 <= up[0] <= 4000:
            out["should have been up 1.3 s after it was helped: %s" % up] = 1
    if "CONTEST" in env:
        # It goes on with its kill: no standing up, no new body for the other games.
        hit = calls(40)[0][0] if calls(40) else None
        broke = [(ms - hit, n) for n in (24, 25, 41) for ms, _ in calls(n) if hit and 0 < ms - hit < 3000]
        if hit is None or broke or not any(who == "S" and m[0] == 10 and mm.u16(m, 15) == 90 and m[-1] == 4 for _, who, m in log):
            out["should have gone on with its contested kill: %s" % broke] = 1
    if "HELP" in env:
        said = [a for _, a in calls(42)]
        if len(said) != 1 or len(said[0]) != 15 or said[0][:7].hex() != "0100c005090000" or not 1.2 < struct.unpack_from("<f", said[0], 11)[0] - struct.unpack_from("<f", said[0], 7)[0] < 1.4:
            out["should have helped its teammate up: %s" % [a.hex() for a in said]] = 1
    if "LEDGE" in env:
        hits = calls(40)
        if not hits or hits[0][1][18:24].hex() != "162109001090":
            out["should have killed its target from the wall: %s" % [a.hex() for _, a in hits]] = 1
        else:
            up = [p for ms, p in spots if 900 < ms - hits[0][0] < 1400]
            down = [ms - hits[0][0] for ms, a in calls(41) if a == b"\x01\0\x81" and ms > hits[0][0]]
            if not up or max(math.dist(p, (8, 5)) for p in up) > 0.8 or not down or not 2000 < down[0] < 3500:
                out["should have stood on the ledge, then climbed on: %s %s" % (up, down)] = 1
    if "BRING" in env:
        moved = [(ms, a) for ms, a in calls(27) if a[-1] == 0x80]
        flags = [(ms, a.hex()) for ms, a in calls(41) if moved and -50 <= ms - moved[0][0] < 400]
        after = [p for ms, p in spots if moved and 150 < ms - moved[0][0] < 400]
        if len(moved) != 1 or calls(53) or [a for _, a in flags] != ["010001", "010081"]:
            out["should have been teleported once: %s %s %s" % (moved, flags, calls(53))] = 1
        elif not after or not 3.5 < math.dist(after[0][:2], (-40, -40)) < 21:
            out["should have landed within 20 m of the host: %s" % after[:1]] = 1
    if env.get("SET") == "ghost":
        cast, state, moved = calls(55), calls(53), calls(27)
        go = [ms for ms, a in state if a == b"\x04"]
        if len(cast) != 1 or [a for _, a in state] != [b"\x03", b"\x04"] or not 3300 < go[0] - cast[0][0] < 3900:
            out["should have teleported once: %s %s" % (cast, state)] = 1
        else:
            before = [p for ms, p in spots if cast[0][0] + 300 < ms < go[0] - 100]
            after = next(p for ms, p in spots if ms > go[0] + 150)
            jump = ((after[0] - before[-1][0]) ** 2 + (after[1] - before[-1][1]) ** 2) ** 0.5
            if max(abs(p[i] - before[0][i]) for p in before for i in (0, 1)) > 0.05 or not 14 < jump < 46 or not any(a[-1] == 0x80 for ms, a in moved if abs(ms - go[0]) < 100):
                out["should have stood still, then gone 15 to 45 m away: %.1f m" % jump] = 1
    if "DROP" in env or "ABOVE" in env:
        hits = [(ms, a) for ms, a in calls(40)]
        if not hits or hits[0][1][14:24].hex() != "000080bf020001021090"[:20]:
            out["should have jumped on its target: %s" % [a.hex() for _, a in hits]] = 1
        elif not any(hits[0][0] + 1000 < ms < hits[0][0] + 1400 and abs(p[0] - float(env["HOST_AT"].split(",")[0])) < 0.5 for ms, p in spots):
            out["didn't land on its target"] = 1
    if "CIVILIANS" in env:
        if env["CIVILIANS"] == "grid":  # as the host puts them there, without those the bot sent off
            people = [(x, y) for x in range(-44, 45, 8) for y in range(-44, 45, 8)]
            sent = {mm.u32(a, 6) - 0x06000100 for _, a in calls(129) if a[:6].hex() == "08000101c005"}
            people = [q for i, q in enumerate(people) if i not in sent]
        else:
            people = [(r * math.cos(6.2832 * (i + r / 20) / n), r * math.sin(6.2832 * (i + r / 20) / n)) for r, n in ((7, 18), (9.5, 24)) for i in range(n)]
        near = min((math.dist(p, q), p) for _, p in spots for q in people)
        if near[0] < 0.6:
            out["walked through somebody: %.2f m at %s" % near] = 1
        still, last = 0, None
        for ms, p in spots:
            if last and math.dist(p, last[1]) < 0.3:
                still = max(still, ms - last[0])
            else:
                last = (ms, p)
            if math.hypot(*p) < 3:
                break
        if still > 3000:
            out["stood about for %.1f s on the way to its target" % (still / 1000)] = 1
    return out


def main():
    server = os.path.abspath(sys.argv[1])
    with open(mm.PROFILE) as f:
        profile = mm.json.load(f)
    logs, failed = {}, False
    if len(sys.argv) > 2:  # only the scenes with one of these in their name
        only = {name: v for name, v in RUNS.items() if any(a in name for a in sys.argv[2:])}
        RUNS.clear()
        RUNS.update(only)
    with tempfile.TemporaryDirectory() as tmp:
        threads = [threading.Thread(target=run, args=(server, tmp, n, env, logs)) for n, (env, _) in enumerate(RUNS.values())]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        for n, (name, (env, wanted)) in enumerate(RUNS.items()):
            log = logs.get(n, [])
            # The profile is about one match, so it stops where the next one begins.
            end = next((i for i, (_, who, m) in enumerate(log) if "REMATCH" in env and who == "S" and m[0] == 2 and m[6:] == b"\xa1\0"), len(log))
            problems, notes = mm.check(log[:end], 2, profile)
            # Revives, Teleport and getting onto a roof came after the profile was recorded; check_new_moves and check_building
            # know how they go.
            for p in [p for p in problems if ("BUILDING" in env and re.search("S2C_GettingRelevant > own: next is", p)) or (("REVIVE" in env or "STREAK" in env) and p.startswith("stunned: ")) or ("HELP" in env and "42 M2All_WantsInteract" in p) or (
                    env.get("SET") == "ghost" and re.search("5[35] M2All|PostRespawn > own: b is 1", p) or
                    # what the recorded teleport of a player says instead of a respawn
                    "BRING" in env and "PostRespawn > own: b is 1" in p)]:
                del problems[p]
            # A new body says where it is before it is announced, else other games let it slide there from 0, 0.
            shown = next((ms for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 25), None)
            first = next((ms for ms, who, m in log if who == "R" and m[0] == 2 and mm.u32(m, 1) >> 22 == 23 and m[5] == 1
                          and m[6:].hex() != "c000000000400000000000"), None)
            if shown and first and not 20 <= shown - first < 150:
                problems["announced its body %d ms after its first position" % (shown - first)] = 1
            seen = {m for m in wanted if re.search(r"\b%s x" % m, notes[0])}
            if "refused" in wanted and any(who == "R" and m[0] == 10 and mm.u16(m, 15) == 28 for _, who, m in log):
                problems["died although the host called the kill off"] = 1
            hits = attacks(log)
            if "FIGHT" in env and "STEALTH" in env:  # it runs up to the target although that one sees it (at 0, 0)
                spots = [(ms, mm.position(m[6:])) for ms, who, m in log if who == "R" and m[0] == 2 and mm.u32(m, 1) >> 22 == 23 and m[5] == 1]
                near = [(ms, (p[0] ** 2 + p[1] ** 2) ** 0.5) for ms, p in spots if p]
                ran = [a for a, b in zip(near, near[5:]) if 4 < b[1] < a[1] < 15 and b[0] - a[0] < 1000 and a[1] - b[1] > 3.5 * (b[0] - a[0]) / 1000]
                if len(ran) < 3:
                    problems["should have run at its target in plain view"] = 1
            if "FINISH" in env:  # those on a body, seen apart from the kills
                done = [m[17:21].hex() for _, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 40 and m[17 + 18] == 6]
                if done != ([] if env["FINISH"] == "own" else ["0103c005"]):
                    problems["ground finishes: %s" % done] = 1
                fell = [ms for ms, who, m in log if who == "S" and m[0] == 10 and mm.u16(m, 15) == 90 and m[21:25].hex() == "0103c005"]
                stab = [ms for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 40 and m[17 + 18] == 6]
                if fell and stab and not 3200 < stab[0] - fell[0] < 5000:  # players wait until the body lies still
                    problems["finished the body %d ms after the verdict" % (stab[0] - fell[0])] = 1
                hits = [h for h in hits if h[1] != 0x05c00301] or [(False, 0x05c00001, 0)]  # its own target may be out of reach
            if "ESCORT" in env:
                hits = [h for h in hits if h[1] >> 22 != 24]  # VIPs, counted below
            wanted_stun = {"kill": False, "stun": True}.get(env.get("FIGHT"), True if "FOCUS" in env else None)
            if wanted_stun is None and hits:
                problems["attacked although it shouldn't: %s" % hits] = 1
            elif wanted_stun is not None and "RUNNER" not in env and "KEEP" not in env and (not hits or any(
                    h[0] != wanted_stun or h[1] != (0x05c00201 if "SECOND" in env else 0x05c00001) or h[2] > (4.6 if "DROP" in env or "ABOVE" in env else 15 if env.get("SET") == "marksman" else 2.4) for h in hits)):
                problems["should have %s the host's player: %s" % ("stunned" if wanted_stun else "killed", hits)] = 1
            others = sum(1 for _, who, m in log if who == "R" and m[0] == 17 and mm.u32(m, 7) == 0x0a000101)
            if others != 2:
                problems["said %d times that it heard of two handovers between two others, should be once for each" % others] = 1
            if "SAVED" in env and not any(who == "R" and m[0] == 10 and mm.u16(m, 15) == 22 for _, who, m in log):
                problems["never used the saved climb"] = 1
            if "CLIMBER" in env and not os.path.exists(os.path.join(tmp, str(n), "data", "climbs", "flat.txt")):
                problems["didn't save the climb"] = 1
            if "CLIMBER" in env:
                problems.update(check_climb(log))
            if "CROWD" in env:
                answered = {mm.u16(m, 1) for _, who, m in log if who == "R" and m[0] == 8}
                if not set(range(0x3f, 0x3f + int(env["CROWD"]))) <= answered:
                    problems["didn't answer for every character it was handed"] = 1
                # Given back with a count one up, and said twice: otherwise the host ignores it and
                # nobody moves the character any more.
                back = {}
                for _, who, m in log:
                    if who == "R" and m[0] == 17 and mm.u32(m, 3) == 0x00c00002:
                        back.setdefault(mm.u32(m, 7), []).append(m[15])
                if back != {0x06000018 + i: [4 + i % 3] * 2 for i in range(int(env["CROWD"]))}:
                    problems["didn't give every character back: %s" % back] = 1
            if "LENT" in env:
                got, back = {}, {}
                for ms, who, m in log:
                    if who == "S" and m[0] == 17 and mm.u32(m, 11) == 0x00c00002:
                        got.setdefault(mm.u32(m, 7), ms)
                for ms, who, m in log:
                    if who == "R" and m[0] == 17 and mm.u32(m, 3) == 0x00c00002:
                        back.setdefault(mm.u32(m, 7), ms)
                gone = next(ms for ms, who, m in log if who == "R" and m[0] == 2 and mm.u32(m, 1) == 0x00c00002 and m[5] == 4 and m[6] == 4)
                for i in range(3):  # the Deck kept those for minutes
                    if not gone - 1000 < back.get(0x0ac00001 + i, 0) <= gone:
                        problems["should have kept the crowd's object until it left"] = 1
                for obj in range(0x06000300, 0x06000305):
                    steps = [ms for ms, who, m in log if who == "R" and m[0] == 2 and mm.u32(m, 1) == obj and m[5] == 1 and m[6] >> 2 == 0x27]
                    if len(steps) < 2 or not 3000 <= back.get(obj, 0) - got[obj] < 17000:
                        problems["a civilian stood still with it: %d steps, %d ms" % (len(steps), back.get(obj, 0) - got[obj])] = 1
            if "SECOND" in env:
                with open(os.path.join(tmp, str(n), "host.txt"), errors="replace") as f:
                    told = f.read()
                for sign in ("SECOND PLAYER linked", "sees a hit on 0x5c00201", "create 05c00101", "card 05c00101", "create 04c00101", "create 07000101",
                             "create 08c00101", "call 25 05c00101", "delete 05c00101", "SECOND PLAYER told goodbye"):
                    if sign not in told:
                        problems["the other player's game never got: " + sign] = 1
            if "BREAKERS" in env:
                # [(ms, object, step, its id)], from either side
                def triggers(side):
                    return [(ms, mm.u32(m, 11), mm.u32(m, 21), mm.u32(m, 29)) for ms, who, m in log
                            if who == side and m[0] == 10 and mm.u16(m, 15) == 148]
                ours, ids = triggers("R"), {e[1]: e[3] for e in triggers("S")}
                if any(ids.get(e[1]) != e[3] for e in ours):
                    problems["named the wrong chase breaker"] = 1
                steps = "".join(str(e[2]) for e in ours)
                # Walking through one doesn't close it, running does.
                if env["BREAKERS"] == "run" and "SET" not in env and not re.fullmatch(r"(02)*023(023?)*0?", steps):
                    problems["should have closed a chase breaker behind it: %s" % ours] = 1
                if env["BREAKERS"] == "shut":
                    shut = max([e[0] for e in triggers("S")], default=0)
                    hit = [ms for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 40]
                    if not hit or not 6000 <= hit[0] - shut <= 25000:
                        problems["should have waited 6 s at the closed chase breaker: %s" % [h - shut for h in hit]] = 1
            if "TUCK" in env:
                # Out of sight into the hay; 3 s later the host jumps into the same one, which pushes the bot out.
                moves = [(ms, m[17 + 6], m[17 + 12:17 + 14].hex()) for ms, who, m in log
                         if who == "R" and m[0] == 10 and mm.u16(m, 15) == 21]
                if [e[1:] for e in moves[:4]] != [(1, "0461"), (0, "1804"), (1, "180f"), (0, "1811")] or \
                        not 2800 <= moves[2][0] - moves[0][0] <= 4500:
                    problems["should have hidden until it was pushed out: %s" % moves] = 1
            if "HIDE" in env and not os.path.exists(os.path.join(tmp, str(n), "data", "spots", "flat.txt")):
                problems["didn't save the hiding spot"] = 1
            problems.update(check_abilities(log, env))
            problems.update(check_strides(log))
            if "CLIMBER" not in env:  # that one repeats a player's own drop
                problems.update(check_drops(log))
            problems.update(check_deaths(log))
            problems.update(check_new_moves(log, env))
            if "TEAM" in env:
                # The team opposite the host's, a character, then a spawn point, one at the start of each round.
                asked = [(mm.u16(m, 15), m[21:23].hex() if mm.u16(m, 15) == 103 else tuple(struct.unpack_from("<6I", m, 17)[2:4]))
                         for _, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) in (103, 122)]
                mate = env["TEAM"] == "mate"
                if asked != [(103, "0000" if mate else "0100")] + [(122, (2, 15 if "SIDES" in env else 7))] * (2 if "ARTIFACT" in env or "CHESTS" in env or "ESCORT" in env else 3):
                    problems["should have picked team %d and spawned three times: %s" % (1 if mate else 2, asked)] = 1
                # One character for the whole team, picked after the real players.
                host_at = [ms for ms, who, m in log if who == "S" and m[0] == 2 and mm.u32(m, 1) == 0x06400001 and m[6] == 0x88]
                skins = [(ms, m[21]) for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 102]
                if len(skins) != 1 or not host_at or skins[0][0] < host_at[0] or (skins[0][1] == 0x42) != mate:
                    problems["picked the wrong character or too early: %s, host at %s" % (skins, host_at)] = 1
            if "BUILDING" in env:
                problems.update(check_building(log, env))
            if "USED" in env:
                problems.update(check_slowed(log))
            if "REMATCH" in env:
                if env["REMATCH"] == "team":
                    picks = [mm.u16(m, 15) for _, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) in (102, 103)]
                    if picks != [102, 103, 102]:  # the first match has no teams
                        problems["should have picked a character, then a team and a character: %s" % picks] = 1
                else:
                    problems.update(check_rematch(log))
            if "HIDE" in env:
                # The kind of kill says where the victim was: 0x11 = in a hiding spot.
                kinds = [m[17 + 18] for _, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 40]
                moves = [(m[17 + 6], m[17 + 12:17 + 14].hex()) for _, who, m in log
                         if who == "R" and m[0] == 10 and mm.u16(m, 15) == 21]
                if env["HIDE"] == "saw" and (kinds[:1] != [0x11] or moves):
                    problems["should have killed its target in the hiding spot: %s %s" % (kinds, moves)] = 1
                if env["HIDE"] == "lost" and (kinds[:1] != [0] or moves[:4] != [(1, "0461"), (0, "1804"), (1, "180f"), (0, "1811")]):
                    problems["should have pushed its target out, then killed it: %s %s" % (kinds, moves)] = 1
            if "FINISHED" in env:
                # Other games drop a move that names an older hit than the last one on the body.
                at = next((struct.unpack_from("<f", m, 23)[0] for _, who, m in log if who == "S" and m[0] == 10 and mm.u16(m, 15) == 40 and m[17 + 18] == 6), None)
                moves = [struct.unpack_from("<f", m, 17)[0] for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 21]
                if at is None or not moves or moves[-1] < at:
                    problems["its moves name an older hit than the finish: %s, finish %s" % (moves, at)] = 1
            if "TEAM" in env and env["TEAM"] != "mate":
                # Every round starts with the first numbered move.
                back = [i for i, (_, who, m) in enumerate(log) if who == "R" and m[0] == 10 and mm.u16(m, 15) == 27]
                for i in back:
                    first = next((m for _, who, m in log[i:] if who == "R" and m[0] == 10 and mm.u16(m, 15) == 21), None)
                    if first is None or first[17 + 7] != 0 or first[29:33].hex() != "060a0e08":
                        problems["a spawn without its first move"] = 1
            if "ASSASSIN" in env:
                said = [m[6:].hex() for _, who, m in log if who == "R" and m[0] == 2 and mm.u32(m, 1) == 0x05c00101 and m[5] == 2 and m[6] in (0x8d, 0x8e)]
                if said[:3] != ["8d000000000100c00500", "8d0100c0050000000000", "8e0100c00500"]:
                    problems["should have locked the runner: %s" % said] = 1
            if "SPAWNAT" in env:
                with open(os.path.join(tmp, str(n), "host.txt"), errors="replace") as f:
                    first = re.search(r"BOT BODY first \((\S+), (\S+),", f.read())
                want = list(map(float, env["SPAWNAT"].split()))
                if not first or max(abs(float(a) - b) for a, b in zip(first.groups(), want)) > 0.6:
                    problems["should have appeared at %s: %s" % (env["SPAWNAT"], first and first.group(0))] = 1
            if "NOCOMPASS" in env:
                with open(os.path.join(tmp, str(n), "server.txt"), errors="replace") as f:
                    if "sees its target 05c00001" not in f.read():
                        problems["never saw its target"] = 1
                with open(os.path.join(tmp, str(n), "host.txt"), errors="replace") as f:
                    box = re.search(r"BOT BOX (\S+) (\S+)", f.read())
                if not box or max(map(float, box.groups())) > 26:
                    problems["left the part Deathmatch is played on: %s" % (box and box.group(0))] = 1
            if "CORRUPT" in env:
                worn = [(ms, m[7]) for ms, who, m in log if who == "R" and m[0] == 2 and mm.u32(m, 1) == 0x05c00101 and m[5] == 2 and m[6] == 0x89]
                points = [ms for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 75 and m[23] == 0x2a]
                asked = [struct.unpack_from("<6I", m, 17)[2:4] for _, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) == 122]
                own = worn[0][1] if worn else 0x3f
                # What the host ends a round by: (corrupted, in the round), and since when it was clean.
                told = [int.from_bytes(m[6:], "big") >> 6 for _, who, m in log
                        if who == "R" and m[0] == 2 and mm.u32(m, 1) == 0x05c00101 and m[5] == 2 and m[6] == 0x85 and m[7] >> 6 == 1]
                told = [(t & (1 << 152) - 1).to_bytes(19, "big") for t in told]
                state = [(t[0], t[2]) for t in told]
                if state != [(0, 1), (0, 1), (1, 1), (0, 0), (0, 1)] or not 0 < mm.u32(told[1], 3) < mm.u32(told[1], 11):
                    problems["told the host about being corrupted: %s" % [t.hex() for t in told]] = 1
                if [w[1] for w in worn] != [own, 0x3f, own] or own == 0x3f:
                    problems["should have worn its own character, the Count, its own again: %s" % worn] = 1
                elif not points or any(worn[1][0] < ms < worn[2][0] + 4900 for ms in points):
                    problems["points for being clean at %s, worn %s" % (points, worn)] = 1
                if asked[1:] != [(0, 7), (2, 16)]:
                    problems["asked for its spawn points with %s" % asked] = 1
            if "GROUP" in env:
                with open(os.path.join(tmp, str(n), "host.txt"), errors="replace") as f:
                    told = f.read()
                if "BLEND 9074000802" not in told:
                    problems["never blended with the group"] = 1
            if "ESCORT" in env:
                with open(os.path.join(tmp, str(n), "host.txt"), errors="replace") as f:
                    told = f.read()
                far = re.search(r"VIP FAR ([0-9.]+)", told)
                if told.count("VIP KILLED") != 2 if env["ESCORT"] == "kill" else not far or float(far.group(1)) > 8:
                    problems["should have %s" % ("killed both VIPs" if env["ESCORT"] == "kill" else "stayed by a VIP: %s" % (far and far.group(0)))] = 1
            if "CHESTS" in env:
                with open(os.path.join(tmp, str(n), "host.txt"), errors="replace") as f:
                    told = f.read()
                if told.count("CHEST EMPTIED") != 2 or "CHEST LEFT" in told:
                    problems["should have stayed by one chest and then the other"] = 1
            if "PRIZE" in env:
                acts = [(ms, mm.u16(m, 15), m[17:]) for ms, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) in (72, 75, 76)]
                held = [ms for ms, meth, _ in acts if meth == 76]
                if [a[1] for a in acts][:4] != [72, 75, 76, 76] or abs(held[1] - held[0] - 5030) > 150 or acts[0][2][:4].hex() != "a559090f":
                    problems["should have taken the artifact and got points for it: %s" % [(a[0], a[1], a[2].hex()) for a in acts]] = 1
            if "ARTIFACT" in env:
                acts = [mm.u16(m, 15) for _, who, m in log if who == "R" and m[0] == 10 and mm.u16(m, 15) in (156, 157, 158, 159, 160)]
                if acts[:3] != [160, 156, 159] if env["ARTIFACT"] == "dropped" else acts[:2] != [156, 159]:
                    problems["should have taken the enemy's artifact home: %s" % acts] = 1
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
    if not failed and len(sys.argv) < 3:
        for mistake, log in broken_copies(logs[0]):
            if not mm.check(log, 2, profile)[0]:
                print("PROBLEM the check didn't notice: " + mistake)
                failed = True
    if DROPS:
        print("drops: " + "; ".join(DROPS))
    print("FAILED" if failed else "bots match the recorded players")
    return failed


if __name__ == "__main__":
    sys.exit(main())
