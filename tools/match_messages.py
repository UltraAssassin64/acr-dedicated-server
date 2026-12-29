#!/usr/bin/env python3
"""The game's in-match messages: what each one contains, and how real players use them.

  match_messages.py decode <log> [--station N]    print the messages of a log
  match_messages.py profile <log>=<station>...    write tools/match_profile.json from recordings of real players
  match_messages.py check <log> --station N       compare a (bot) station's messages with the profile

A log has one message per line: "<ms> <R|S> <hex>" (R = sent by the joining station, S = by the host), as written
by bot_peer_fakehost.py with DUMP=<file>. The profile holds only derived facts (which messages, flags, constant
field values, order and delays); no recording, name or address is in it.

Layouts were read from the message writers in ACRMP.exe. Bits run MSB first within a byte, multi-byte values are
little-endian. ref = 1 bit "has handle" + u32 handle, or without a handle the u32 id of an entity; buf = u16
length + bytes; vec16 = s16 x*100, s16 y*100, u16 z*100+1.
"""
import argparse
import collections
import json
import os
import struct
import sys

# id name field[:kind]=type ... Kinds: h handle, index the sender's station index, t varies (only parsed),
# transition/relevant state blobs; no kind = the value is compared with the recorded ones.
LAYOUTS = """
17 S2C_SetMoveReplicationMode on=u8
18 C2S_SetSpawnState set=u8 station_index:index=u32
19 OnSendToEntity
20 OnSendDecoyToEntity user:t=ref from:t=ref k0:t=bit k1:t=bit k2:t=bit k3:t=bit k4:t=bit k5:t=bit a:t=u64 b:t=u64 c:t=u16 d:t=u8
21 S2C_Transition hit:t=u32 state:transition=buf
22 S2C_TransitionToLedgeClimb a:t=u64 b:t=u32 c:t=u8 d:t=climb
23 S2C_TransitFromLedgeOrClimbToDieRagdoll
24 S2C_GettingIrrelevant
25 S2C_GettingRelevant next=u8 hit:t=u32 state:relevant=buf
26 C2S_NeedsResynchro a:t=ref
27 S2C_PostRespawn pos:t=vec16 facing:t=vec16 time:t=u64 b=bit
28 S2C_NotifyDamageKill killer:h=ref victim:h=ref
29 S2C_NotifyHumiliation a:t=u32 b:t=u32
30 R2M_SendApplyThrowingKnifeEffects a:t=u32 b:t=u32 c:t=u32 d:t=u32
31 M2All_ApplyThrowingKnifeEffects a:t=u32 b:t=u32
32 M2R_SendKickVictim a:t=ref b:t=vec16
33 M2R_ChaseExpertActivated a:t=u8
34 M2R_ResilienceActivation a:t=u8
35 M2R_ResistanceActivation a:t=u8
36 M2R_SlowedByFirecrackers
37 M2R_AutobashActivation a:t=u8
38 M2R_AnimusHackActivation a:t=u8
39 M2R_EasyChaseBreakerActivation a:t=ref
40 M2All_WantsKill victim:h=u32 hit:t=buf
41 M2All_WantsNotifyGameplayInfo info=buf
42 M2All_WantsInteract a:t=u32 b:t=buf
43 M2All_WantsBreakInteraction a:t=u32 b:t=buf
44 M2S_HeyWhatAboutThisConflict a:t=u32 b:t=u32 c:t=u32 d:t=u8 e:t=u32
45 M2All_Suicide
46 M2R_DefensiveLock a:t=u32 b:t=u32
47 M2All_Taunt a:t=bit b:t=u32
48 M2All_StartedNewEvent a:t=u8
49 M2All_IsSilenced a:t=bit
50 M2All_SwapSkinEventWithId a:t=u32 b:t=u32 c:t=u32
51 M2R_BlendInMasterCoordinator a:t=u32 b:t=bit
52 M2S_UpdateFixedTermContractTimeLimit hunter:h=u32 target:h=u32 limit:t=u32
53 M2All_SetCastingTeleportState a:t=u8
54 M2S_TeleportSpawnPointList a:t=buf
55 M2All_UseTeleportRespawn a:t=u32
56 S2M_SetInfected a:t=bit
57 S2M_SetInfectedAtRoundStart
58 M2R_PerformBehindLook on=u8
59 M2D_CollidedEvent a:t=ref b:t=vec c:t=u8 d:t=u8 e:t=u8
60 D2M_CollidedEvent a:t=ref b:t=vec c:t=u8 d:t=u8 e:t=u8
61 D2M_RequestPosition
62 RMC_SetGroupTarget a:t=ref b:t=ref
63 D2M_RequestSwapSkin a:t=u32 b:t=bit c:t=u8
64 D2M_SendDamageKillEvent a:t=ref
65 D2M_EndExclusiveReaction
66 D2M_RemoteStun a:t=ref
67 C2S_ChangeSingleTarget a:t=u32 b:t=u32 c:t=u16
68 C2S_RemoveSingleTarget a:t=u32 b:t=u32
69 C2S_RemoveSingleTargetFromAll a:t=u32
70 C2S_NotifyDamageKill a:t=ref b:t=u32
71 U2A_NotifyEscape chaser:h=u32 prey:h=u32 kind:t=u8 state:t=u8 zero=u32 time:t=u32 near:t=bit b=bit chasers:t=u8
72 U2A_NotifyTagModeEvent a:t=u32 b:t=u32 c:t=u32 d:t=u8 e:t=u32 f:t=u32 g:t=u32
73 U2A_NotifyChase chaser:h=u32 prey:h=u32
74 U2A_DisplayTeamMateScore a:t=u16 b:t=u32
75 U2A_NotifySpecialScore a:t=buf
76 U2A_NotifySpecialScoreModify a:t=buf b:t=u32 c:t=bit d:t=u8
77 U2A_NotifyTrainingBonus a:t=buf b:t=u8 c:t=u32 d:t=u32
78 U2A_SetMaxOverTimeStreak a:t=u32 b:t=u32 c:t=bit
79 M2R_RequestChase a:t=u32 b:t=u32 c:t=bit
80 R2M_NotifyTag a:t=u32 b:t=u32
81 M2R_UpdateTagData a:t=buf
82 M2R_SetDUALAssassin
83 M2R_SetDUALTarget
84 M2R_UpdateScore a:t=buf
85 M2R_NextRound
86 M2R_SetRoundStart a:t=u64
87 M2R_UpdateTeamInfo a:t=buf
88 M2R_UpdateTeamValidity a:t=buf
89 R2M_DispatchConflict a:t=u32 b:t=u32 c:t=buf
90 M2A_DispatchConflictResolution attacker:h=u32 victim:h=u32 time:t=u32 hit:t=buf b:t=u8
91 M2A_UnreliableDispatchConflictResolution a:t=buf
92 R2M_WantsToContestConflict a:t=u32 b:t=u32 c:t=buf
93 D2M_NPCWantsKill a:t=u32 b:t=u32 c:t=buf
94 M2D_NPCWantsKill a:t=u32 b:t=u32 c:t=buf
95 R2M_DispatchInteraction a:t=u32 b:t=u32 c:t=buf
96 M2A_DispatchInteractionStateUpdate a:t=u32 b:t=u32 c:t=buf
97 M2A_DispatchGameplayInfoToNewPlayer a:t=buf
98 C2M_SendAllInteractionInformationToMaster a:t=u32 b:t=buf
99 S2C_NotifyGameModeEvent a:t=u8 b:t=u16 c:t=u32
100 S2C_NotifySetTimeOfDay a:t=u32 b:t=bit c:t=bit
101 S2C_NotifyCoteChanged a:t=u32 b:t=u16
102 C2S_Skin_WantToSelectSkin player:h=u32 character:t=u8 look:t=buf slot=u8
103 C2S_Team_WantToSelectTeam a:t=u32 b:t=u8 c:t=u8
104 M2D_FindVIParoundFor a:t=u32 b:t=u32
105 M2D_FindVIParoundMinMax a:t=u32 b:t=u32 c:t=u8 d:t=u32 e:t=u32 f:t=u32 g:t=u32 h:t=u32 i:t=u32 j:t=bit
106 M2D_FindVipGroupAround a:t=u32 b:t=u32 c:t=u8 d:t=u8 e:t=u32 f:t=u32 g:t=u32 h:t=u32 i:t=u32 j:t=u32 k:t=u32
107 C2S_FindOrSpawnVipInLimits a:t=u32 b:t=u32 c:t=u32 d:t=u32 e:t=u32 f:t=u32 g:t=u32 h:t=u32 i:t=bit j:t=u32
108 S2C_NotifyVIPLocated a:t=u8 b:t=u32
109 M2D_UnsetVIP a:t=u32
110 M2D_RequestVIP a:t=u32 b:t=u32 c:t=bit
111 C2S_MakeVIPsTargetsForPlayer a:t=buf b:t=u32
112 A2S_UpdateVIPSkinList a:t=bit b:t=u32
113 S2C_NotifyReservedSkinForRequestedVIP a:t=u32
114 C2S_Skin_UnselectSkin a:t=u32
115 C2S_Team_UnselectTeam a:t=u32
116 S2C_NotifyDynamicEventStart a:t=u32
117 S2C_NotifyShouldGenerateEvent a:t=u8
118 M2D_SendAllInfected
119 O2O_SendPunkBusterData a:t=buf b:t=u32 c:t=bit
120 O2O_SendPunkBusterKick a:t=u32 b:t=buf
121 O2O_SendMarkAsPbCheater
122 AskSpawnPointToServer station_index:index=u32 b=u32 all=u32 reason:t=u32 player:h=u32 count:t=u32
123 TellServerSpawnIsDone place:t=ref
124 AnswerSpawnPointToDuplica place:t=ref b:t=u32 c=bit
125 C2H_SendUpdatedCustomization a:t=u8 b:t=buf
128 R2A_KnifeSound kind=u16 victim:h=u32
129 R2M_AbilityActivation data:t=buf on=bit ability:t=u32 user:h=u32
142 AllocSlot a:t=u32 b:t=u32
143 FreeSlot a:t=u32
144 ReserveSlotForNPC a:t=u32 b:t=u32
145 AllocSlotForPlayer a:t=u32 b:t=u32
146 AllocSlotForNPC a:t=u32 b:t=u32
147 ResetSlots
148 OnTrigger a:t=u32 b:t=u32 c:t=u32 d:t=u32 e:t=ref
163 U2A_SendAccoladeValuesToAll a:t=u32 b:t=buf
"""
CLASSES = {3: "station", 19: "member", 23: "player", 24: "npc", 25: "game", 26: "spawns", 28: "sound", 29: "cloud", 30: "abilities", 35: "chatter", 45: "artifact"}
WORLD = {5, 18, 24, 37, 38, 39}  # ID ranges, clock, NPCs, benches, haystacks, triggers: not tied to a player's state
# Follow the contracts or the player's own choices, not the moment they happen in.
NOT_TIMED = {"own target", "own state abilities", "own state card", "own state qualities"}
HERE = os.path.dirname(os.path.abspath(__file__))
PROFILE = os.path.join(HERE, "match_profile.json")


def load_layouts():
    out = {}
    for line in LAYOUTS.strip().splitlines():
        num, name, *fields = line.split()
        out[int(num)] = (name, [(*(f.split("=")[0].split(":") + [""])[:2], f.split("=")[1]) for f in fields])
    return out


MESSAGES = load_layouts()


class Bits:
    def __init__(self, data):
        self.bits = "".join(f"{b:08b}" for b in data)
        self.at = 0

    def take(self, n):
        if self.at + n > len(self.bits):
            raise ValueError("too short")
        s = self.bits[self.at:self.at + n]
        self.at += n
        return int.from_bytes(bytes(int(s[i:i + 8], 2) for i in range(0, n, 8)), "little")


def parse_args(method, args, target_class=0):
    """[(field, kind, value)] of one message; ValueError when the bytes don't fit the layout exactly."""
    name, fields = MESSAGES[method]
    if method == 143 and target_class == 38:
        fields = fields + [("b", "t", "u32")]  # benches free a numbered slot, haystacks only name the NPC
    b, out = Bits(args), []
    for field, kind, typ in fields:
        if typ in ("u8", "u16", "u32", "u64"):
            v = b.take(int(typ[1:]))
        elif typ == "bit":
            v = b.take(1)
        elif typ == "ref":
            known, v = b.take(1), b.take(32)
            if not known:
                v = (0, v)
        elif typ in ("vec", "vec16"):
            v = (b.take(16), b.take(16), b.take(16))
        elif typ in ("buf", "str"):
            n = b.take(16) + (typ == "str")
            v = bytes(b.take(8) for _ in range(n))
        else:
            return out  # a climb block: layout known, never recorded
        out.append((field, kind, v))
    if len(b.bits) - b.at >= 8:
        raise ValueError("%d bytes left over" % ((len(b.bits) - b.at) // 8))
    return out


def u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def u16(b, o):
    return struct.unpack_from("<H", b, o)[0]


def position(d):
    """(x, y) in metres of a player's movement update (NetPos comes first), or None."""
    if d[0] >> 6 != 3:
        return None
    bits = int.from_bytes(d[:5], "big") >> 6 & 0xFFFFFFFF
    return tuple(v / 100 for v in struct.unpack("<hh", bits.to_bytes(4, "big")))


def unbundle(m):
    if m[:1] != b"\x0f":
        return [m]
    out, o = [], 1
    while o + 4 <= len(m):
        n = u32(m, o)
        if n == 0:
            break
        out += unbundle(m[o + 4:o + 4 + n])
        o += 4 + n
    return out


def read_log(path):
    out = []
    with open(path) as f:
        for line in f:
            p = line.split()
            if len(p) >= 3:
                out += [(int(p[0]), p[1], m) for m in unbundle(bytes.fromhex(p[-1]))]
    return out


class Side:
    """One station's view: turns its messages into comparable events."""

    def __init__(self, station):
        self.station = station
        self.player = 0x05c00001 | (station - 1) << 8

    def who(self, handle):
        if isinstance(handle, tuple):
            return "entity"
        if handle == 0:
            return "none"
        if handle >> 22 == 23:
            return "own" if handle == self.player else "other"
        return CLASSES.get(handle >> 22, "class%d" % (handle >> 22))

    def event(self, m):
        """(key, details) or None for traffic that isn't about the player's state."""
        t = m[0]
        if t == 10:
            method, target = u16(m, 15), u32(m, 11)
            if target >> 22 in WORLD or method == 119:  # 119 = PunkBuster
                return None
            key = "%d %s > %s" % (method, MESSAGES[method][0] if method in MESSAGES else "?", self.who(target))
            facts = {"flags": "%x" % u32(m, 3)}
            if method not in MESSAGES:
                return key, facts
            try:
                fields = parse_args(method, m[17:], target >> 22)
            except ValueError:
                return key, facts  # check() reports it
            for field, kind, v in fields:
                if kind == "h":
                    facts[field] = self.who(v)
                elif kind == "index":
                    facts[field] = "own" if v == self.station else "wrong %d" % v
                elif kind in ("transition", "relevant"):
                    facts[field] = "%d bytes, type %02x" % (len(v), v[0])
                    if method == 21:
                        key += " type %02x" % v[0]
                elif kind == "":
                    facts[field] = v.hex() if isinstance(v, bytes) else str(v)
                    if method in (17, 41, 58):  # the value says which step this is
                        key += " " + facts[field]
            return key, facts
        if t == 2:
            obj, ds = u32(m, 1), m[5]
            if obj >> 22 in WORLD or obj >> 22 in (25, 26):
                return None
            if obj >> 22 == 23:
                if obj != self.player:
                    return "update of another player's object", {}
                if ds != 2:
                    return None  # movement: checked by the unit tests
                d = m[6:]
                # Small flags compare whole, larger blocks by which one they are.
                if d[0] == 0x8e:
                    return "own target", {"target": self.who(u32(d, 1)) if len(d) >= 5 else "none"}
                if len(d) == 2 and d[0] & 0xf0 == 0xb0:  # state flags: which ones, in any combination
                    bits = (d[0] & 15) << 4 | d[1] >> 4
                    return "own flags %02x" % bits, {"flags on": bits}
                if len(d) == 3 and d[0] == 0x86:
                    return "own map vote", {}  # recorded without a vote only (860000)
                if len(d) <= 3:
                    return "own state " + d.hex(), {}
                block = {0x7f: "qualities", 0xc0: "abilities"}.get(d[1], "card") if d[0] == 0x84 else "%02x.." % d[0]
                return "own state " + block, {}
            return "%s update set %d" % (self.who(obj), ds), {}
        if t == 18 and u32(m, 1) >> 22 not in WORLD:
            return "create " + CLASSES.get(u32(m, 1) >> 22, "class%d" % (u32(m, 1) >> 22)), {}
        if t == 4 and u32(m, 1) >> 22 not in WORLD:
            return "delete " + CLASSES.get(u32(m, 1) >> 22, "class%d" % (u32(m, 1) >> 22)), {}
        return None


# What the station went through, and the messages that tell so. Each moment lasts until the next one.
def moments(log, side, sent, received):
    """[(moment, how long it lasted in ms, [(delay ms, key, facts)])] with every event of `side` between two moments."""
    out, spawned, start = [], False, None

    def begin(moment, ms):
        nonlocal start
        if out:
            out[-1][1] = ms - start
        out.append([moment, 0, []])
        start = ms

    for ms, who, m in log:
        if start is None:
            begin("join", ms)
        if who == received and m[0] == 10:
            method, args, hit = u16(m, 15), m[17:], None
            if method == 124 and side.station != 1:
                begin("respawn" if spawned else "spawn", ms)
                spawned = True
            elif method == 40 and u32(args, 0) == side.player and args[14:18] == b"\0" * 4 and args[18] != 6:  # else poisoned (dies later), or a stab at the body
                hit = args
            elif method == 90 and u32(args, 4) == side.player:
                hit = args[4:8] + args[12:]
                if args[-1] not in (1, 8):  # the host calls the hit off
                    begin("refused", ms)
                    hit = None
            if hit and not (out[-1][0] in ("killed", "stunned") and ms - start < 3000):
                begin("stunned" if hit[23] & 8 and hit[18] not in (0x30, 0x32) else "killed", ms)  # the Animus Hack kills
        if who != sent:
            continue
        e = side.event(m)
        if e:
            if e[0] == "delete member":
                begin("leave", ms)
            out[-1][2].append((ms - start, *e))
    if out:
        out[-1][1] = log[-1][0] - start
    return out


def summary(events):
    """First delay of every key: {key: ms}, in order of appearance."""
    first = {}
    for ms, key, _ in events:
        first.setdefault(key, ms)
    return first


def build_profile(recordings):
    keys = collections.defaultdict(lambda: collections.defaultdict(set))
    runs = collections.defaultdict(list)
    flags = 0
    for path, station in recordings:
        log = read_log(path)
        for side, sent, received in ((Side(station), "R", "S"), (Side(1), "S", "R")):
            found = moments(log, side, sent, received)
            for moment, _, events in found:
                if side.station == 1:  # without the host's own duties
                    events = [e for e in events if e[1].startswith(("own", "71 ", "73 ")) or "> own" in e[1]]
                for _, key, facts in events:
                    keys[key]
                    for k, v in facts.items():
                        keys[key][k].add(v)
                        if k == "flags on":
                            flags |= v
                if side.station != 1 or moment == "stunned":
                    runs[moment].append(summary(events))
    timeline = {}
    for moment, seen in runs.items():
        steps = {}
        for key in set.intersection(*(set(s) for s in seen)) - NOT_TIMED:
            at = [s[key] for s in seen]
            if moment != "join" and max(at) - min(at) > 1500:
                continue  # there every time, but not because of this moment
            steps[key] = [min(at), max(at)]
        order = sorted(steps, key=lambda k: (steps[k][0], list(seen[0]).index(k)))
        before = [[a, b] for i, a in enumerate(order) for b in order[i + 1:]
                  if all(list(s).index(a) < list(s).index(b) for s in seen)]
        if moment == "join":  # its pace is the player's, in the menus: only the order counts
            steps = {k: [0, 0] for k in steps}
        timeline[moment] = {"seen": len(seen), "steps": {k: steps[k] for k in order}, "before": before}
    return {"keys": {k: {f: sorted(v) for f, v in sorted(keys[k].items())} for k in sorted(keys)}, "flags": flags, "timeline": timeline}


SLACK_MS = 1000  # a bot may be this much earlier or later than the recorded players


def check(log, station, profile):
    """(problems, notes) of a station's messages against the profile."""
    side, problems, used = Side(station), collections.Counter(), set()
    for ms, who, m in log:
        if m[0] == 10 and u16(m, 15) in MESSAGES:
            try:
                parse_args(u16(m, 15), m[17:], u32(m, 11) >> 22)
            except ValueError as e:
                problems["%s: %s %s doesn't fit its layout: %s" % (who, u16(m, 15), MESSAGES[u16(m, 15)][0], e)] += 1
                if who == "R":
                    continue
        if who != "R":
            continue
        if m[0] == 10 and u16(m, 15) == 21 and len(m) >= 29:
            # The game reads {state, move} for type 0, one more byte for 2 and 4, and what the move needs (whom, where) only
            # for 1, 3 and 5. With the wrong type it drops the rest, and the body stands there without the move.
            size, kind, tail = u16(m, 21), m[23], m[29:]
            if size != 6 + len(tail) or not {0: len(tail) == 2, 2: len(tail) == 3, 4: len(tail) == 3, 1: len(tail) > 2, 3: len(tail) > 3, 5: len(tail) > 3}.get(kind):
                problems["S2C_Transition %s doesn't fit type %d" % (tail.hex(), kind)] += 1
        e = side.event(m)
        if not e:
            continue
        key, facts = e
        used.add(key)
        if "flags on" in facts:
            if facts["flags on"] & ~profile["flags"]:
                problems["unknown state flags %02x" % (facts["flags on"] & ~profile["flags"])] += 1
            continue
        if key not in profile["keys"]:
            problems["never sent by a real player: " + key] += 1
            continue
        for field, v in facts.items():
            if v not in profile["keys"][key].get(field, []):
                problems["%s: %s is %s, real players: %s" % (key, field, v, ", ".join(profile["keys"][key].get(field, [])))] += 1
    found, checked = moments(log, side, "R", "S"), collections.Counter()
    for i, (moment, lasted, events) in enumerate(found):
        checked[moment] += 1
        want = profile["timeline"].get(moment)
        if not want:
            continue
        first = summary(events)
        for key, (lo, hi) in want["steps"].items():
            if key not in first:
                full = moment == "join" or (moment == "killed" and [m[0] for m in found[i + 1:i + 2]] == ["respawn"])
                if full or lasted > hi + SLACK_MS:  # otherwise it ended too early to tell
                    problems["%s: missing %s" % (moment, key)] += 1
            elif moment != "join" and not lo - SLACK_MS <= first[key] <= hi + SLACK_MS:
                problems["%s: %s after %.1f s, real players %.1f-%.1f s" % (moment, key, first[key] / 1000, lo / 1000, hi / 1000)] += 1
        for a, b in want["before"]:
            if a in first and b in first and list(first).index(a) > list(first).index(b):
                problems["%s: %s comes before %s, real players do it the other way round" % (moment, b, a)] += 1
    notes = ["moments checked: " + ", ".join("%s x%d" % c for c in checked.items()),
             "real players also sent, this station didn't: " + ("; ".join(k for k in profile["keys"] if k not in used) or "nothing")]
    return problems, notes


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=["decode", "profile", "check"])
    ap.add_argument("logs", nargs="+")
    ap.add_argument("--station", type=int, default=2)
    a = ap.parse_args()
    if a.command == "profile":
        profile = build_profile([(p.rsplit("=", 1)[0], int(p.rsplit("=", 1)[1])) for p in a.logs])
        with open(PROFILE, "w", newline="\n") as f:
            f.write("{\n" + ",\n".join('"%s": %s' % (part, json.dumps(v) if not isinstance(v, dict) else "{\n" + ",\n".join(
                " %s: %s" % (json.dumps(k), json.dumps(x)) for k, x in v.items()) + "\n}") for part, v in profile.items()) + "\n}\n")
        print("%d kinds of message, moments: %s" % (len(profile["keys"]), ", ".join(profile["timeline"])))
        return 0
    failed = 0
    for path in a.logs:
        log = read_log(path)
        if a.command == "decode":
            for ms, who, m in log:
                if m[0] == 10 and u16(m, 15) in MESSAGES:
                    fields = " ".join("%s=%s" % (f, v.hex() if isinstance(v, bytes) else v) for f, _, v in parse_args(u16(m, 15), m[17:], u32(m, 11) >> 22))
                    print(ms, who, u16(m, 15), MESSAGES[u16(m, 15)][0], "on %08x" % u32(m, 11), fields)
            continue
        with open(PROFILE) as f:
            problems, notes = check(log, a.station, json.load(f))
        print("%s: %s" % (path, "OK" if not problems else "%d kinds of problem" % len(problems)))
        for p, n in problems.items():
            print("  PROBLEM %s%s" % (p, " (x%d)" % n if n > 1 else ""))
        for n in notes:
            print("  " + n)
        failed |= bool(problems)
    return failed


if __name__ == "__main__":
    sys.exit(main())
