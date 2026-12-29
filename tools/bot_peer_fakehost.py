#!/usr/bin/env python3
"""Scripted Net-Z host for testing `bot join` without the game: run the server, type
`bot host 127.0.0.1:<port>` and `bot join`, and run this with the same port. It answers the way the
real host did in the two-PC capture (handshake, JOIN_RESPONSE, ID ranges) and prints what the bot sends.
Environment: HOST_AT=x,y,z (the host stands there, and 20 m up between 20 s and 26 s),
HUNT=1 (contract: bot -> host), NOKILL=1, RESYNC=1, CHASE=1 (the host chases it from 14 s on),
DUMP=<file> (every message, for match_messages.py), VERDICT=1 (the kill arrives only as the host's conflict resolution), REFUSE=1 (the host calls the kill off), RIVALS=1|2|3 (two players kill it at once and only one kill counts, in either order; three hits in a row that do not count), FINISHED=1 (the dead bot's body is finished by the host), BREAKERS=run (chase breakers all around, which the host walks through first), BREAKERS=shut (a ring of them around the host, closed when the bot is 10 m away), TUCK=1 (jumps into the hay the bot hides in, 3 s after it), SECOND=1 (another player's game, station 3, connects to the bot at 12 s and stands at 15, 15; it is the bot's target), CROWD=n (hands n NPCs over at once, as when a body appears in a crowd), RUNNER=1, USED=1 (see below), FINISH=1 (somebody else kills a target of the bot 5 m away at 14 s; FINISH=own: the bot is said to have done it), CIVILIANS=1 (two rings of people stand around the host), CONTEST=1 (the target stuns the bot while it is being killed), REVIVE=1 (a teammate helps the stunned bot up 2 s later), ARTIFACT=1 (with TEAM=1, see below), HELP=1 (with TEAM=mate: the host's player is stunned at 20 s, 6 m from the bot), DROP=1 or LEDGE=1 (hands the bot its target when it stands on a roof or is up a wall), STUN=1 (stun it at 15 s, or STUN=hack: with the Animus Hack, which kills it; the host's own time stamps are negative for 2 s, as in the game)."""
import math, os, socket, struct, sys, time, zlib
PORT=int(sys.argv[1])
s=socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind(("127.0.0.1",PORT)); s.settimeout(0.05)
HOSTSIG=0xccaa0152; SESS=0xbe
def csum(b): 
    w=len(b)//4; t=sum(struct.unpack_from("<%dI"%w,b)) & 0xffffffff
    r=sum(b[w*4:]); r+= (t&255)+((t>>8)&255)+((t>>16)&255)+((t>>24)&255)
    return r&255
def pkt(t,flags,sess,sig,seq,payload=b"",csig=None,frag=0,vp=0x11):
    b=bytes([vp,vp,t|(flags<<3),sess])+struct.pack("<IH",sig,seq)
    if t in (0,1): b+=struct.pack("<I",csig or 0)
    if t==2: b+=bytes([frag])
    if flags&8: b+=struct.pack("<H",len(payload))
    b+=payload; return b+bytes([csum(b)])
def parse(d):
    out=[];o=0
    while o+11<=len(d):
        p=d[o:]; t=p[2]&7; f=p[2]>>3; q=10+(4 if t in(0,1) else 0)+(1 if t==2 else 0)
        if f&8: n=struct.unpack_from("<H",p,q)[0]; tot=q+2+n+1; pl=p[q+2:q+2+n]
        else: tot=len(p); pl=p[q:-1]
        if csum(p[:tot-1])!=p[tot-1]: print("BAD CHECKSUM", p[:tot].hex())
        seq=struct.unpack_from("<H",p,8)[0]; sig=struct.unpack_from("<I",p,4)[0]
        csig=struct.unpack_from("<I",p,10)[0] if t in(0,1) else None
        frag=p[q-1] if t==2 else 0
        out.append(dict(t=t,f=f,sess=p[3],sig=sig,seq=seq,csig=csig,pl=pl,frag=frag,vp=p[0],size=tot)); o+=tot
    return out
def frame(m): b=struct.pack("<I",len(m))+m; return b+bytes([csum(b)])
def unframe(d):
    o=0;r=[]
    while o+4<=len(d):
        n=struct.unpack_from("<I",d,o)[0]
        if n==0: break
        fb=d[o:o+4+n]
        if csum(fb)!=d[o+4+n]: print("BAD FRAME CHECKSUM")
        r.append(d[o+4:o+4+n]); o+=5+n
    return r
def bundle(ms): return b"\x0f"+b"".join(struct.pack("<I",len(m))+m for m in ms)+b"\0\0\0\0"
peer=None; jsig=None; jsess=None; rel=1; got=[]; done=False
def send(b): s.sendto(b,peer)
DUMP=open(os.environ["DUMP"],"w") if os.environ.get("DUMP") else None  # for match_messages.py check
def dump(who,m):
    if DUMP: DUMP.write("%d %s %s\n"%(time.time()*1000,who,m.hex())); DUMP.flush()
def rsend(msg):
    global rel
    dump("S",msg)
    send(pkt(2,14,SESS,jsig,rel,b"\0"+frame(msg))); rel+=1
def u32(b,o): return struct.unpack_from("<I",b,o)[0]
JOINER=0x00c00002; HOST=0x00c00001
gens=[0x01400013,0x01400017,0x0140001c,0x01400023,0x01400005]
idcalls={}
t_end=time.time()+float(sys.argv[2]) if len(sys.argv)>2 else time.time()+12; migrated=False; handed={}; returned=set(); t_join=None

def ds1_pos(x,y,t,z=0.0):
    # NetPlayer ds1 holding NetPos only (see src/bots/move.h)
    bits="11"
    for v in (int(round(x*100))&0xffff, int(round(y*100))&0xffff, (int(round(z*100))+1)&0x7fff):
        for b in struct.pack("<H",v): bits+=f"{b:08b}"
    for b in struct.pack("<f",t): bits+=f"{b:08b}"
    bits+="00"; bits+="0"*(-len(bits)%8)
    return bytes(int(bits[i:i+8],2) for i in range(0,len(bits),8))
signs=[]; expect=[0]
def resync():  # C2S_NeedsResynchro, as the game asks when transitions come out of order
    rsend(bytes.fromhex("0a7800070800000100c000")+struct.pack("<I",0x05c00101)+bytes.fromhex("1a008080600280"))
def read_pos(d):
    bits="".join(f"{b:08b}" for b in d)
    if bits[:2]!="11": return None
    by=lambda o,n: bytes(int(bits[o+i:o+i+8],2) for i in range(0,n,8))
    x,y=struct.unpack("<hh",by(2,32)); z=struct.unpack("<H",by(34,16))[0]; t=struct.unpack("<f",by(50,32))[0]
    signs.append((time.time(),t<0)); return x/100,y/100,round(abs(t),2),((z&0x7fff)-1)/100
def contracts(pairs,players):  # (hunter, target) or (hunter, target, seconds left)
    d=bytes([len(pairs)])+b"".join(bytes([e[0],e[1],0x88])+struct.pack("<f",e[2]) if len(e)>2 else bytes([*e,0]) for e in pairs)+bytes([len(players)])+b"".join(struct.pack("<I",p) for p in players)
    bits="11"+"".join(f"{b:08b}" for b in struct.pack("<H",len(d))+d)+"0"; bits+="0"*(-len(bits)%8)
    return bytes(int(bits[i:i+8],2) for i in range(0,len(bits),8))
def skins_used(*picks,left=0):  # NetGameInfo's list of characters in use: (character, player handle)
    look=bytes.fromhex("0f"+"00"*28+"ed1d0f0065230f"+"00"*9+"aaf0a15f000000ff729371ca000000ff")
    d=bytes([len(picks)])+b"".join(bytes([c])+look+b"\x01"+struct.pack("<I",p)+bytes([left]) for c,p in picks)
    return b"\x02"+struct.pack("<I",0x06400001)+b"\x02\x88"+struct.pack("<H",len(d))+d+b"\0"
TAKEN=int(os.environ.get("TAKEN","0"),16)  # the host's own character
SWAP=int(os.environ.get("SWAP","0"),16)    # what the bot gets instead of its pick
CIVILIANS=[(x,y) for x in range(-44,45,8) for y in range(-44,45,8)] if os.environ.get("CIVILIANS")=="grid" else [(r*math.cos(6.2832*(i+r/20)/n),r*math.sin(6.2832*(i+r/20)/n)) for r,n in ((7,18),(9.5,24)) for i in range(n)] if os.environ.get("CIVILIANS") else []
def npc_place(x,y,speed=0):  # 6 bits, u8 speed, s16 x, s16 y, 2 bits
    v=0x27
    for b in struct.pack("<Bhh",int(speed*40),round(x*100),round(y*100)): v=v<<8|b
    return (v<<2).to_bytes(6,"big")
contested=[0.0,b""]; civil=[False]; helped=[0]; hosts_help=[0.0]
HOST_AT=[float(v) for v in os.environ["HOST_AT"].split(",")] if os.environ.get("HOST_AT") else None
hunted=[False]
# FIGHT=kill: the bot's target stands still. stun: a pursuer runs at the bot. calm: a pursuer strolls up to it, blended.
# MANY=1: it gets contracts on two others too, who aren't there, as in Manhunt. POISON=1: a player poisons the bot at 14 s, which works 6.5 s later. RUNNER=1: that target runs. USED=1: a player throws knives at the bot at 14 s, a smoke bomb at 21 s and leaves a
# tripwire bomb at its feet at 28 s. CLOSURE=1: the host shuts the breakers with that ability, not by passing them.
RUNNER=os.environ.get("RUNNER"); used=[0]; dodge=[0.0]
KEEP=float(os.environ.get("KEEP","1.5"))  # how close a pursuer comes
FINISH=os.environ.get("FINISH"); finish_at=[0]; body_done=[0]
FIGHT=os.environ.get("FIGHT"); fight_pos=[0.0,0.0]; verdicts=[]; poisoned=[]
def fight_step(dt):
    if RUNNER and hunted[0]:  # round in circles, a little slower than the bot runs
        a=time.time()*4.0/18; fight_pos[0]=18*math.cos(a); fight_pos[1]=18*math.sin(a)
    if FIGHT!="kill" and bot_pos and hunted[0]:
        dx,dy=bot_pos[-1][0]-fight_pos[0],bot_pos[-1][1]-fight_pos[1]; d=(dx*dx+dy*dy)**.5
        go=min((5.0 if FIGHT=="stun" else 1.7)*dt,max(0,d-KEEP))
        if go>0: fight_pos[0]+=dx/d*go; fight_pos[1]+=dy/d*go
    return fight_pos[0],fight_pos[1],0.0
# HIDE=saw: the target jumps into a hiding spot when the bot is 8 m away. HIDE=lost: before the bot has a body.
HIDE=os.environ.get("HIDE"); hide_at=[0.0]; hide_step=[0]; tnum=[0]
def host_transition(typ,state):
    a=struct.pack("<fHBBf",0,6+len(state),typ,tnum[0],100+time.time()-t_join)+state; tnum[0]+=1
    rsend(bytes.fromhex("0a7800070800000100c0000100c0051500")+a)
def hide_tick():
    if not hide_step[0]:
        near=bot_pos and (bot_pos[-1][0]**2+bot_pos[-1][1]**2)**.5<8
        if HIDE=="lost" or near:
            hide_step[0]=1; hide_at[0]=time.time(); print("HOST HIDES")
            host_transition(1,bytes.fromhex("04610707000124009b1ef99a"))
    elif hide_step[0]==1 and time.time()-hide_at[0]>1: hide_step[0]=2; host_transition(0,b"\x18\x04")
# REMATCH=1: a map vote at 18 s, then on to the next match, with the messages and pauses of the recorded ones.
REMATCH=os.environ.get("REMATCH"); re_step=[0]
def upd(obj,h): return b"\x02"+struct.pack("<I",obj)+b"\x02"+bytes.fromhex(h)
def delete(obj): return b"\x04"+struct.pack("<I",obj)
def match_mode(m): return upd(0x08000001,(int("11"+"".join(f"{b:08b}" for b in (1,0,0,0,1,m))+"000000",2)).to_bytes(7,"big").hex()+"00")  # what the host is about to play
def newobj(obj): return b"\x12"+struct.pack("<II",obj,HOST)+b"\x02\x01"
REMATCH_STEPS=[(18.0,lambda:[upd(0x05c00001,"860000")]),(20.0,lambda:[upd(0x05c00001,"868000")]),(23.0,lambda:[upd(0x06400001,"c08000002c18")]),
    (24.0,lambda:[upd(0x05c00001,"b0084dbff0")]),(24.05,lambda:[delete(o) for o in (0x05c00001,0x06400001,0x06800001)]+[upd(0x04c00001,"a100")]),
    (24.27,lambda:[upd(0x04c00001,"a000")]),(24.38,lambda:[upd(0x04c00001,"a400")]),
    (24.5,lambda:[newobj(0x0680000a),newobj(0x0640000a),newobj(0x05c0000a),upd(0x04c00001,"a400"),upd(0x04c00001,"a000"),upd(0x0640000a,"9010")]),
    (31.0,lambda:[upd(0x05c0000a,"893fff000000")])]
if REMATCH=="team":
    # Teams first: phase 2 and an empty list 3.5 s after the objects, characters only once the bot has a team.
    REMATCH_STEPS[-2]=(24.5,lambda:[newobj(0x0680000a),newobj(0x0640000a),newobj(0x05c0000a),upd(0x04c00001,"a400"),upd(0x04c00001,"a000"),match_mode(14)])
    REMATCH_STEPS[-1]=(28.0,lambda:[upd(0x0640000a,"c08000002c08"),b"\x0a"+struct.pack("<HIIIH",0x7b,0x3007,HOST,0x0640000a,88),upd(0x0640000a,team_list((0,0x05c0000a)))])
def rematch_team(m):
    rsend(bundle([upd(0x0640000a,team_list((0,0x05c0000a),(m[21],u32(m,17)))),upd(0x0640000a,"900c"),upd(0x0640000a,"9010")]))
    rsend(b"\x02"+struct.pack("<I",0x0640000a)+skins_used((0x42,0x05c0000a),left=3)[5:])
def rematch_tick(el):
    while re_step[0]<len(REMATCH_STEPS) and REMATCH_STEPS[re_step[0]][0]<=el:
        print("REMATCH step", re_step[0]); rsend(bundle(REMATCH_STEPS[re_step[0]][1]())); re_step[0]+=1
# TEAM=mate: two players against one, so the bot joins the host's team.
# TEAM=1: a private Manhunt lobby. Team select with the host in team 0, character select, the match, a second round at 30 s.
TEAM=os.environ.get("TEAM"); team_step=[0,0.0,False]
def gi(h): rsend(b"\x02"+struct.pack("<I",0x06400001)+b"\x02"+bytes.fromhex(h))
def team_list(*players):  # (team, player handle)
    d=b""
    for team in sorted({t for t,_ in players}):
        ps=[p for t,p in players if t==team]
        d+=struct.pack("<BIBB",team,ps[0],4-len(ps),len(ps))+b"".join(struct.pack("<I",p) for p in ps)
    return "89"+struct.pack("<HB",1+len(d),len({t for t,_ in players})).hex()+d.hex()+"00"
TEAMS=[(0,0x05c00001)]+([(1,0x05c00201),(1,0x05c00301)] if TEAM=="mate" else [])
def team_tick(el):
    step,at,picked=team_step; now=time.time()
    def to(n): team_step[0]=n; team_step[1]=now; print("LOBBY step", n)
    if step==0: gi("c08000002c08"); gi(team_list(*TEAMS)); to(1)
    if step==2: gi("900c"); gi("9010"); to(3)
    if step==3 and now-at>4 and not team_step[2]:
        team_step[2]=True; print("HOST picks 42"); rsend(skins_used((0x42,0x05c00001),*[(0x3a,p) for t,p in TEAMS[1:]],left=3))
    if step==4 and now-at>5: gi("8a01e020000000"); rsend(b"\x02"+struct.pack("<I",0x05c00001)+b"\x02"+bytes.fromhex("893fff000000")); to(5)
    if step==5 and now-at>1.5: gi("b01b00d4a50140000000002c04"); gi("9014"); to(6)
    # The host changes the match length in the middle of a round: no new round.
    if step==6 and el>22 and team_step[2]!="longer": team_step[2]="longer"; gi("9eb520400000000002c080")
    if step==6 and el>28 and not ARTIFACT and not CHESTS and not ESCORT: gi("9c0000000000000002c0b800000000"); to(7)
    if step==7 and el>31: gi("9db520400000000002c080"); to(8)
# ARTIFACT=1 (with TEAM=1): Artifact Assault. The bot's artifact lies where it begins, the host's 16 m away with the host behind it.
# The host hunts the bot on its side, says who holds an artifact, and takes it home.
ARTIFACT=os.environ.get("ARTIFACT"); art_home=[]; art_said=[False,0.0]
def art_bits(holder,t,home,scored=0):
    return "".join(f"{b:08b}" for b in struct.pack("<I4f",holder,t,*home))+str(scored)
def art_state(i,holder,t,scored=0,at=None):
    rsend(b"\x02"+struct.pack("<I",0x0b400001+i)+b"\x02"+int("1010"+art_bits(holder,t,at or art_home[i],scored)+"000",2).to_bytes(21,"big"))
def artifact_tick(el):
    if not art_home and bot_pos and team_step[0]>=6:
        x,y=bot_pos[-1][:2]; way=-1 if x>0 else 1
        art_home.extend([(x+16*way,y,0.0),(x,y,0.0)])
        # ARTIFACT=offmesh: the bot's circle lies 6 m beyond the edge of the navmesh, as on Imperial.
        if ARTIFACT=="offmesh": art_home[:]=[(x,math.copysign(48,y),0.0),(x,math.copysign(66,y),0.0)]
        for i,head in enumerate(("f8ffbff15","f63fbff15")):
            bits=f"{int(head,16):036b}"+"1"+art_bits(0,-1.0,art_home[i])+"00"
            rsend(b"\x12"+struct.pack("<II",0x0b400001+i,HOST)+bytes.fromhex("02010001")+int(bits,2).to_bytes(25,"big"))
        print("ARTIFACTS", art_home)
        # ARTIFACT=dropped: the host's player was shot with the bot's, 9 m from its place.
        if ARTIFACT=="dropped": art_state(1,0x05c00001,el); art_state(1,0,el+1,at=(x+9*way,y,0.0))
    if art_home and bot_pos and not art_said[0] and math.dist(bot_pos[-1][:2],art_home[0][:2])<7:
        art_said[0]=True; print("CONTRACT host -> bot")
        rsend(b"\x02"+struct.pack("<I",0x06400001)+b"\x02"+contracts([(0,1)],[0x05c00001,0x05c00101]))
    if art_said[1] and el>art_said[1]: art_said[1]=0.0; art_state(0,0,-1.0)
def artifact_call(meth,m,el):
    at=bot_pos[-1][:2]
    if meth==156:
        print("ARTIFACT TAKEN", round(math.dist(at,art_home[0][:2]),1)); art_state(0,0x05c00101,struct.unpack("<f",m[33:37])[0])
    elif meth==160:
        print("ARTIFACT RETURNED", round(math.dist(at,(art_home[1][0]+(art_home[0][0]-art_home[1][0])*9/16,art_home[1][1])),1)); art_state(1,0,-1.0)
        rsend(b"\x0a"+struct.pack("<HIIIH",0x7a,0x3007,HOST,0x0b400002,161)+m[17:25])
    elif meth==159:
        print("ARTIFACT HOME", round(math.dist(at,art_home[1][:2]),1)); art_state(0,0,struct.unpack("<f",m[21:25])[0],1); art_said[1]=el+3
        rsend(b"\x0a"+struct.pack("<HIIIH",0x7a,0x3007,HOST,0x0b400001,162)+m[17:25])
# PRIZE=1: Steal the Artifact. Everybody is after an artifact that only the map file places; who takes it is hunted by the host.
PRIZE=os.environ.get("PRIZE"); PRIZE_ID=0x0f0959a5; PRIZE_AT=(12.0,9.0,0.0); prize_told=[False]
def prize_state(holder,el):
    rsend(b"\x02"+struct.pack("<I",0x06400001)+b"\x02\x8e"+struct.pack("<IBIIB3fBfB",PRIZE_ID,0,holder,0,0,*PRIZE_AT,0,el,0))
def prize_tick(el):
    if bot_pos and not prize_told[0]:
        prize_told[0]=True; rsend(b"\x02"+struct.pack("<I",0x06400001)+b"\x02"+contracts([(0,2),(1,2)],[0x05c00001,0x05c00101,PRIZE_ID]))
def prize_call(m,el):
    print("PRIZE TAKEN", round(math.dist(bot_pos[-1][:2],PRIZE_AT[:2]),1)); prize_state(0x05c00101,el)
    rsend(b"\x02"+struct.pack("<I",0x06400001)+b"\x02"+contracts([(0,1)],[0x05c00001,0x05c00101]))
# CHESTS=1 (with TEAM=1): Chest Capture, the bot is the thief. The host empties a chest once somebody was within 6 m for 3 s.
CHESTS=os.environ.get("CHESTS"); chest=[]; chest_seen=[0.0,0.0]
def nibbles(h): return bytes.fromhex(h+"0"*(len(h)%2))
def place(x,y,z): return struct.pack("<3h",*(round(v*100) for v in (x,y,z))).hex()
def chest_says(i,h): rsend(b"\x02"+struct.pack("<I",0x06c00001+i)+b"\x02"+nibbles(h))
def chest_tick(el):
    if not bot_pos or team_step[0]<6 or el<14: return
    if not chest:
        x,y=bot_pos[-1][:2]; way=-1 if x>0 else 1
        chest.extend([[x+14*way,y,0.0,1],[x+14*way,y+13*(-1 if y>0 else 1),0.0,1]])
        for i,c in enumerate(chest):
            rsend(b"\x12"+struct.pack("<II",0x06c00001+i,HOST)+bytes.fromhex("02010001")+nibbles("c0003"+place(*c[:3])+"bf7000000"))
        rsend(b"\x02"+struct.pack("<I",0x06400001)+b"\x02"+contracts([(0,1)],[0x05c00001,0x05c00101])); chest_seen[1]=el
        print("CHESTS", chest); return
    near=[i for i,c in enumerate(chest) if c[3] and math.dist(bot_pos[-1][:2],c[:2])<6]
    if near and not chest_seen[0]: chest_says(near[0],"b050001"+"0101c005"+"0")
    if near:
        chest_seen[0]+=el-chest_seen[1]
        if chest_seen[0]>3: chest[near[0]][3]=0; chest_seen[0]=0; chest_says(near[0],"c00000"); chest_says(near[0],"b0100000"); print("CHEST EMPTIED", near[0])
    elif chest_seen[0]: print("CHEST LEFT after", round(chest_seen[0],1), "chests", chest, "the bot's way", bot_pos[-40::4]); chest_seen[0]=0
    chest_seen[1]=el
# ESCORT=kill or guard (with TEAM=1): two civilians of ours walk up and down as the VIPs of our team or the bot's.
ESCORT=os.environ.get("ESCORT"); vips=[]; vip_at=[0.0]; vip_far=[]; vip_gone={}
VIPS=(0x06000201,0x06000202)
def vip_place(i,el):  # 24 m up and down at 1.4 m/s
    x,y=vips[i]; s=(1.4*el)%48; return x+(s if s<24 else 48-s)*(-1 if x>0 else 1),y
# GROUP=1: five civilians of group 29 walk up and down together near the bot.
GROUP=os.environ.get("GROUP"); crowd=[]; crowd_at=[0.0]
def crowd_place(i,el):  # from beside the bot 24 m past the middle of the map, and back
    s=(1.6*(el-crowd_at[1]))%48; s=s if s<24 else 48-s; return crowd[i][0]+s*crowd_at[2],crowd[i][1]+s*crowd_at[3]
def crowd_tick(el):
    if not bot_pos or el<9: return
    new=not crowd
    if new:
        x,y=bot_pos[-1][:2]; l=max(1,math.hypot(x,y)); crowd_at.extend([el+0.9,-x/l,-y/l])
        crowd.extend([(x-3*x/l+a,y-3*y/l+b) for a,b in ((0,0),(1.1,0.2),(-1.1,-0.1),(0.4,1.2),(-0.6,1.1))])
    if os.environ.get("LENT") and el>13 and 0x0ac00001 not in handed:  # the bot gets them all, and three objects of the crowd
        for i,obj in enumerate([0x06000300+i for i in range(len(crowd))]+[0x0ac00001+i for i in range(3)]):
            handed[obj]=[0x70+i,3,0,0]; rsend(b"\x11"+struct.pack("<HIII",0x70+i,HOST,obj,JOINER)+b"\x03"+bytes.fromhex("010000000200c000"))
    if 0x0ac00001 in handed: return
    if new or el-crowd_at[0]>2.2:
        crowd_at[0]=el
        for i in range(len(crowd)):
            place=npc_place(*crowd_place(i,el+0.9),1.6)
            rsend((b"\x12"+struct.pack("<II",0x06000300+i,HOST)+b"\x02\x01"+place+b"\0"*24) if new else b"\x02"+struct.pack("<I",0x06000300+i)+b"\x01"+place)
            if new: rsend(b"\x02"+struct.pack("<I",0x06000300+i)+b"\x02"+((0x26<<42|(32+i)<<36|0x1d000200<<4).to_bytes(6,"big")))
def vip_tick(el):
    if not bot_pos or team_step[0]<6 or el<14: return
    if not vips:
        x,y=bot_pos[-1][:2]; near=4 if ESCORT=="kill" else 12; vips.extend([(x,y+near*(-1 if y>0 else 1)),(x,y+(near+4)*(-1 if y>0 else 1))])
        for i,v in enumerate(VIPS): rsend(b"\x12"+struct.pack("<II",v,HOST)+b"\x02\x01"+npc_place(*vip_place(i,el),1.4)+b"\0"*24)
        rsend(b"\x02"+struct.pack("<I",0x06400001)+b"\x02"+contracts([(0,1),(1,2),(1,3)] if ESCORT=="kill" else [(1,0),(0,2),(0,3)],[0x05c00001,0x05c00101,*VIPS]))
        print("VIPS", vips)
    for i,v in enumerate(VIPS):
        if vip_gone.get(v)==0: continue
        if v in vip_gone:
            if el>vip_gone[v]:
                vip_gone[v]=0; rsend(b"\x0a"+struct.pack("<HIIIH",0x7a,0x3007,HOST,0x06400001,109)+struct.pack("<I",v)); rsend(delete(v))
        elif el-vip_at[0]>2.2: rsend(b"\x02"+struct.pack("<I",v)+b"\x01"+npc_place(*vip_place(i,el+1),1.4))
    if el-vip_at[0]>2.2: vip_at[0]=el
    if ESCORT=="guard" and el>vip_at[0]: vip_far.append(min(math.dist(bot_pos[-1][:2],vip_place(i,el)) for i in (0,1)))
def vip_hit(a,el):
    v=u32(a,0)
    if v in VIPS and v not in vip_gone:
        vip_gone[v]=el+10; print("VIP KILLED", round(math.dist(bot_pos[-1][:2],vip_place(VIPS.index(v),el)),1), a.hex())
        rsend(b"\x0a"+struct.pack("<HIIIH",0x77,0x3007,HOST,0x06400001,90)+struct.pack("<I",0x05c00101)+a[:4]+struct.pack("<f",100+el)+a[4:]+b"\x01")
        left=[w for w in VIPS if w not in vip_gone]
        rsend(b"\x02"+struct.pack("<I",0x06400001)+b"\x02"+contracts([(0,1)]+[(1,2+i) for i in range(len(left))],[0x05c00001,0x05c00101,*left]))
# CORRUPT=1: Corruption. The bot is clean, gets killed (at 9 s, as always) and comes back corrupted; then the round is over
# and in the next one the host is the corrupted one.
CORRUPT=os.environ.get("CORRUPT"); corrupt_step=[0]
def side0(player): return b"\x0a"+struct.pack("<HIIIH",0x7b,0x3007,HOST,0x06400001,87)+bytes.fromhex("12000000000001")+struct.pack("<I",player)+bytes.fromhex("000000010000000000")
def infect(on): return b"\x0a"+struct.pack("<HIIIH",0x7c,0x3007,HOST,0x05c00101,56)+bytes([on])
CORRUPT_STEPS=[(1.0,lambda:[side0(0x05c00001)]),(4.5,lambda:[upd(0x06400001,"b01b00fabc4100000000002c04"),upd(0x06400001,"9014")]),(24.0,lambda:[upd(0x06400001,"9c0000000000000002c0b38080"),infect(0)]),
    (28.0,lambda:[side0(0x05c00001),upd(0x06400001,"9da05c180000000002c080")])]
def corrupt_tick(el):
    while corrupt_step[0]<len(CORRUPT_STEPS) and CORRUPT_STEPS[corrupt_step[0]][0]<=el:
        print("CORRUPT step", corrupt_step[0]); rsend(bundle(CORRUPT_STEPS[corrupt_step[0]][1]())); corrupt_step[0]+=1
TUCK=os.environ.get("TUCK"); tucked=[]  # the hay the bot hides in: [when, its message, where]
BREAKERS=os.environ.get("BREAKERS"); shut_at=[0.0]
ring=[(r*math.cos(6.2832*i/n),r*math.sin(6.2832*i/n)) for r,n in (((24,12),(40,16)) if BREAKERS=="run" else ((6,18),)) for i in range(n)]
def breaker_id(i): return 0x68d78f51+i*0x101
def make_breakers():
    for i in range(len(ring)):
        bits="11"+"".join(f"{b:08b}" for b in struct.pack("<I",breaker_id(i)))+"000000"
        rsend(b"\x12"+struct.pack("<II",0x09c00022+i,HOST)+bytes.fromhex("02010001")+int(bits,2).to_bytes(5,"big"))
def pass_breakers(steps,el):  # the host is at each of them in turn, all in a moment
    for i,(x,y) in enumerate(ring):
        rsend(b"\x02"+struct.pack("<I",0x05c00001)+b"\x01"+ds1_pos(x,y,100+el))
        for step in steps:
            rsend(bytes.fromhex("0a790007300000")+struct.pack("<II",HOST,0x09c00022+i)+b"\x94\0"+struct.pack("<IIII",1,step,0x0426a884,breaker_id(i))+bytes.fromhex("8080600280"))
def breaker_tick(el):
    if BREAKERS=="run" and not shut_at[0] and el>9: shut_at[0]=time.time(); pass_breakers((0,2),el)
    if BREAKERS=="shut" and not shut_at[0] and bot_pos and (bot_pos[-1][0]**2+bot_pos[-1][1]**2)**.5<10:
        shut_at[0]=time.time(); print("SHUT")
        if os.environ.get("CLOSURE"): pass_breakers((0,2),el); active_closure(el)
        else: pass_breakers((0,2,3),el)
# MGR=<handle>: the ability manager is this object, not the first match's.
ABILITY_MGR=int(os.environ.get("MGR","0x07800001"),0); mgr_told=[False]
muted=[0.0]
def mute_tick(el):  # MUTED=1: a mute of 4 s hits the bot when it gets near its target
    if muted[0] or not bot_pos or not hunted[0] or ((bot_pos[-1][0]-fight_pos[0])**2+(bot_pos[-1][1]-fight_pos[1])**2)**.5>4: return
    muted[0]=time.time(); print("MUTE the bot")
    data=struct.pack("<IIffffBI",2364408423,0x05c00001,4.0,6.0,100+el,0.85,1,0x05c00101)
    bits="11"+"".join(f"{b:08b}" for b in struct.pack("<HB",1+len(data),1)+data)+"000000"
    rsend(b"\x02"+struct.pack("<I",ABILITY_MGR)+b"\x02"+int(bits,2).to_bytes(len(bits)//8,"big"))
decoy_at=[0.0]; DECOY_NPC=0x060001f0
def decoy_tick(el):  # DECOYED=1: the host, the bot's target, has a decoy for 6 s, off the bot's way
    if not hunted[0] or not bot_pos: return
    if not decoy_at[0]:
        decoy_at[0]=time.time(); print("DECOY")
        rsend(b"\x12"+struct.pack("<II",DECOY_NPC,HOST)+b"\x02\x01"+npc_place(*decoy_place())+b"\0"*24)
        data=struct.pack("<IIII",2364408404,0x05c00001,0x05c00001,DECOY_NPC)
    elif decoy_at[0]>1 and time.time()-decoy_at[0]>6:
        decoy_at[0]=1.0; print("DECOY over"); data=b""
    else: return
    bits="11"+"".join(f"{b:08b}" for b in struct.pack("<HB",1+len(data),1 if data else 0)+data)+"000000"
    rsend(b"\x02"+struct.pack("<I",ABILITY_MGR)+b"\x02"+int(bits,2).to_bytes(len(bits)//8,"big"))
def decoy_place():  # as far away as 25 m to the side of the line from the bot to the host
    dx,dy=fight_pos[0]-bot_pos[-1][0],fight_pos[1]-bot_pos[-1][1]; d=math.hypot(dx,dy) or 1
    return bot_pos[-1][0]-dy/d*25,bot_pos[-1][1]+dx/d*25
def active_closure(el):  # the ability manager's list with one entry
    data=struct.pack("<IIffB",2308572797,0x05c00001,5.0,100+el,len(ring))+b"".join(struct.pack("<I",breaker_id(i)) for i in range(len(ring)))
    bits="11"+"".join(f"{b:08b}" for b in struct.pack("<HB",1+len(data),1)+data)+"000000"
    rsend(b"\x02"+struct.pack("<I",ABILITY_MGR)+b"\x02"+int(bits,2).to_bytes(len(bits)//8,"big"))
streak_hits=[0]; stunned=[0.0]; resynced=[False]; chased=[0.0]; host_walk=[0.0]; last_host=[0.0]; bot_pos=[]; killed=[False]; refused=[False]
# ASSASSIN=1 (with FIGHT=kill, RUNNER=1): Assassinate. The bot gets its contract only once it has locked the runner.
ASSASSIN=os.environ.get("ASSASSIN")
def handle(m):
    global t_join
    got.append(m)
    t=m[0]
    if ASSASSIN and t==2 and len(m)>=11 and u32(m,1)==0x05c00101 and m[5]==2 and m[6]==0x8e:
        print("LOCK" if u32(m,7) else "UNLOCK", hex(u32(m,7)))
        rsend(b"\x02"+struct.pack("<I",0x06400001)+b"\x02"+(contracts([(1,0)],[0x05c00001,0x05c00101]) if u32(m,7) else contracts([],[])))
    if t==0x0f:
        o=1
        while o+4<=len(m):
            n=u32(m,o)
            if n==0: break
            handle(m[o+4:o+4+n]); o+=4+n
        return
    if t==20:
        n=struct.unpack_from("<H",m,5)[0]; print("GET_PARTICIPANTS", m[7:6+n].decode(errors="replace"))
        rsend(bytes.fromhex("150100000000"))
    elif t==0:
        print("JOIN_REQUEST", m.hex())
        # host opens its direction, then accepts
        send(pkt(0,12,0,0,0))
        t_join=time.time()
    elif t==10:
        call=struct.unpack_from("<H",m,1)[0]; tgt=u32(m,11); meth=struct.unpack_from("<H",m,15)[0]
        if tgt in gens and meth==4:
            cls=tgt&0x3fffff
            rsend(bundle([b"\x02"+struct.pack("<I",tgt)+b"\x01"+bytes.fromhex("01020000feff3f00"),
                          b"\x0b"+struct.pack("<H",call)+bytes.fromhex("01000600")+struct.pack("<II",0x101,0x201)]))
        elif meth==103:
            print("TEAM PICK", m[17:].hex(), "in step", team_step[0])
            if REMATCH=="team": rematch_team(m)
            if team_step[0]==1: gi(team_list(*TEAMS,(m[21],0x05c00101))); team_step[0]=2
        elif meth==128 and os.environ.get("DODGE") and m[17:19]==b"\x08\0": print("THE HOST GETS AWAY"); dodge[0]=time.time()
        elif meth==102:
            print("SKIN PICK", m.hex())
            if TEAM and not team_step[2]: print("TOO EARLY")
            if team_step[0]==3: team_step[0]=4; team_step[1]=time.time()
            if TAKEN: rsend(skins_used((TAKEN,0x05c00001),(SWAP or m[21],0x05c00101)))
        elif PRIZE and meth==72: prize_call(m,time.time()-t_join)
        elif ARTIFACT and meth in (156,159,160): artifact_call(meth,m,time.time()-t_join)
        elif meth==40:
            a=m[17:]; at=struct.unpack("<6h",a[28:40]) if len(a)==49 else ()
            print("BOT HITS", "stun" if a[23]&8 else "kill", hex(u32(a,0)), "at", [v/100 for v in at], "host", fight_pos)
            verdicts.append((time.time(),a))
            if ESCORT: vip_hit(a,time.time()-t_join)
            if os.environ.get("CONTEST") and not contested[0]:  # the host's player stuns the bot in the same moment
                contested[0]=time.time(); print("CONTEST that kill")
        elif meth==122:
            print("ASK SPAWN", m[17:].hex())
            rsend(bundle([bytes.fromhex("0a0100070800000100c000")+m[11:15]+bytes.fromhex("7c00")+bytes.fromhex("0ef49a0f8180000000")]))
        elif meth==123:
            print("TELL SPAWNED", m[17:].hex())
            rsend(bundle([bytes.fromhex("0a0200870500000100c000")+struct.pack("<I",0x05c0010a if re_step[0]>7 else 0x05c00101)+bytes.fromhex("1200")+bytes.fromhex("0101000000")]))
        elif meth==18: print("SET SPAWN STATE (bot)", hex(tgt), m[17:].hex())
        elif meth==25: expect[0]=m[17]; print("RELEVANT, next transition", m[17], m[17:].hex())
        elif meth in (21,22) and m[24 if meth==21 else 29]!=expect[0]:
            print("OUT OF SYNC: transition", m[24 if meth==21 else 29], "expected", expect[0]); resync()
        elif meth in (21,22,71):
            if TUCK and meth==21 and m[23]==1 and m[29:31]==b"\x04\x61" and not tucked: tucked.append((time.time(),m[29:41],None))
            if HIDE and meth==21 and m[23]==1 and m[29:31]==b"\x04\x61" and hide_step[0]==2:
                print("PUSHED OUT by the bot"); hide_step[0]=3; fight_pos[0]-=2
                host_transition(1,bytes.fromhex("180f0712000114000080bf010000b50000000000000000")); host_transition(0,b"\x18\x11")
            if meth in (21,22): expect[0]=(expect[0]+1)&255
            print("RMC", meth, m[17:].hex(), "%.2f s after the stun"%(time.time()-stunned[0]) if stunned[0] else "")
        elif meth in (28,41): print("RMC", meth, m[17:].hex())
    elif t==2 and u32(m,1)==0x05c00101 and m[5]==1:
        p=read_pos(m[6:])
        if p and (p[0] or p[1] or p[3]>1): bot_pos.append(p)
    elif t==2 and u32(m,1)==0x05c00101 and m[5]==2 and len(m)==8 and m[6]&0xf0==0xb0:
        print("BIT FIELD %02x"%((m[6]&15)<<4|m[7]>>4), "%.1f s"%(time.time()-t_join), "at", bot_pos[-1:])
    elif t==2 and u32(m,1)==0x05c00101 and m[5]==2 and m[6]>>2==0x24: print("BLEND", m[6:].hex(), "%.1f s"%(time.time()-t_join), "at", bot_pos[-1:])
    elif t==0x12: print("CREATE", hex(u32(m,1)), "master", hex(u32(m,5)), len(m))
    elif t==0x11:
        call,frm,obj=struct.unpack_from("<HII",m,1)
        if frm==HOST and obj in handed and handed[obj][0]==call:
            # The bot's echo. The game sends its message once more, then the object is the bot's.
            handed[obj][2]+=1
            if handed[obj][2]==1: rsend(m)
        elif frm==JOINER and obj in handed:
            # Back to us. A count that isn't one up is ignored, as in the game.
            h=handed[obj]
            if m[15]!=h[1]+1 or h[2]<2: print("STALE handover ignored", m.hex())
            else:
                h[3]+=1; rsend(b"\x08"+m[1:3]+bytes.fromhex("01000600")); rsend(m)
                if h[3]==2:
                    returned.add(obj); print("NPC back", hex(obj), len(returned), "of", len(handed))
                    # Our own handover once more, late: not a new one.
                    rsend(b"\x11"+struct.pack("<HIII",h[0],HOST,obj,JOINER)+bytes([h[1]])+bytes.fromhex("010000000200c000"))
        elif obj==0x0a000101 and frm==0x00c00003:
            # A handover from another player to us: like the game, answer every echo with one more.
            print("BYSTANDER echo"); rsend(m)
        else: print("MIGRATION", m.hex())
    elif t==0x0d: print("FETCH", m.hex())
# SECOND=1: another player's game. It has its own socket and talks to the bot only.
class Second:
    ME=0x00c00003; PLAYER=0x05c00201; SIG=0x11aa0152; SESSION=0x77
    def __init__(self):
        self.s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM); self.s.bind(("127.0.0.1",0)); self.s.setblocking(False)
        self.sig=None; self.up=False; self.asked=self.moved=0.0; self.out=1; self.loose=0; self.heard=set(); self.pos=[]; self.seen={}
    def send(self,b): self.s.sendto(b,peer)
    def data(self,m,reliable=True):
        if reliable: self.send(pkt(2,14,self.SESSION,self.sig,self.out,b"\0"+frame(m))); self.out+=1
        else: self.send(pkt(2,8,self.SESSION,self.sig,self.loose,b"\0"+frame(m))); self.loose+=1
    def message(self,m):
        if m[0]==0x0f:
            o=1
            while o+4<=len(m):
                n=u32(m,o)
                if n==0: break
                self.message(m[o+4:o+4+n]); o+=4+n
            return
        if m[0]==2 and u32(m,1)==0x05c00101 and m[5]==1:
            p=read_pos(m[6:]); self.pos+=[p] if p else []; return
        kind={4:"delete",18:"create"}.get(m[0],"message %d"%m[0])
        if m[0]==2: kind="update %d"%m[5]
        if m[0]==10: kind="call %d"%struct.unpack_from("<H",m,15)[0]
        what="%s %08x"%(kind,u32(m,11) if m[0]==10 else u32(m,1))
        self.seen[what]=self.seen.get(what,0)+1
        if m[0]==2 and m[5]==2 and m[6]==0x84 and m[7]<0x40: print("SECOND PLAYER card %08x"%u32(m,1))
        if m[0]==10 and struct.unpack_from("<H",m,15)[0]==40: print("SECOND PLAYER sees a hit on", hex(u32(m,17)))
    def tick(self,el):
        t=time.time()
        if not self.sig and t-self.asked>0.5:
            self.asked=t
            self.send(pkt(5,0,0,0,0,b"\0"+struct.pack("<II",9507,0x31)+b"\0"*4,vp=0x51))
        if self.up and t-self.moved>0.1:
            self.moved=t; self.data(b"\x02"+struct.pack("<I",self.PLAYER)+b"\x01"+ds1_pos(15,15,100+el),False)
        while True:
            try: d,_=self.s.recvfrom(4096)
            except OSError: return
            for p in parse(d):
                t_,f=p["t"],p["f"]
                if p["vp"]==0x51:
                    if p["pl"][0]==1: self.send(pkt(0,12,0,0,0))
                elif t_==0 and f&1:
                    self.sig=p["csig"]; self.send(pkt(1,14,self.SESSION,self.sig,self.out,b"\0"+struct.pack("<III",8,self.ME,0),csig=self.SIG)); self.out+=1
                elif t_==0: self.send(pkt(0,9,0,0,0,csig=self.SIG))
                elif t_==1 and f&1: self.up=True
                elif t_==1: print("SECOND PLAYER linked", p["pl"].hex()); self.send(pkt(1,9,self.SESSION,self.sig,p["seq"],b"\0"))
                elif t_==2 and f&1: pass
                elif t_==2:
                    if f&2:
                        self.send(pkt(2,9,self.SESSION,self.sig,p["seq"],frag=p["frag"]))
                        if p["seq"] in self.heard: continue
                        self.heard.add(p["seq"])
                    for m in unframe(p["pl"][1:]): self.message(m)
                elif t_==4 and f&4: self.send(pkt(4,9,self.SESSION,self.sig,p["seq"]))
                elif t_==3 and not f&1: print("SECOND PLAYER told goodbye"); self.send(pkt(3,9,self.SESSION,self.sig,p["seq"]))
    def report(self): print("SECOND PLAYER saw", len(self.pos), "positions, last", self.pos[-1:], "and", sorted(self.seen.items()))
second=Second() if os.environ.get("SECOND") else None
# CLIMBER=1: the host's player goes up a wall, over a roof and jumps down again; the bot should repeat it.
CLIMBER=os.environ.get("CLIMBER"); climb_i=[0]; climb_no=[0]
# (seconds, message, state) and (seconds, x, y, z)
CLIMB_MSGS=[(0.0,41,"010001"),(0.05,22,"4400aa"),(0.6,22,"14ec715000bb"),(1.2,22,"4c281249cc"),(2.0,21,"01 0a0b350300000302"),(2.05,41,"010081"),
            (3.0,41,"010001"),(3.02,21,"01 0402362d00016a7a27c100e91043e6d85f410000000000000000000000000000000000000000000101010000000000000000"),(3.8,21,"01 060a0e08006400000000000000"),(3.85,41,"010081")]
CLIMB_POS=[(0,5,5,0),(0.1,5,5,0.1),(1.8,5,5.1,4),(2.0,5,5.3,4),(3.0,5,8,4),(3.8,5,13,0),(4.2,5,14,0),(99,5,14,0)]
def climb_tick(el):
    t=el-10
    while climb_i[0]<len(CLIMB_MSGS) and CLIMB_MSGS[climb_i[0]][0]<=t:
        _,meth,st=CLIMB_MSGS[climb_i[0]]; climb_i[0]+=1
        if meth==21:
            ty,st=st.split(); st=bytes.fromhex(st)
            a=struct.pack("<fHBBf",0.0,6+len(st),int(ty),climb_no[0],100+el)+st; climb_no[0]+=1
        elif meth==22: a=struct.pack("<QfB",int((100+el)*1000),0.0,climb_no[0])+bytes.fromhex(st); climb_no[0]+=1
        else: a=bytes.fromhex(st)
        rsend(b"\x0a"+struct.pack("<HIIIH",0x79,0x3007 if meth==41 else 0x807,HOST,0x05c00001,meth)+a)
    if t<0: return 5.0,5.0+t*0.3,0.0
    for p,q in zip(CLIMB_POS,CLIMB_POS[1:]):
        if p[0]<=t<=q[0]:
            f=(t-p[0])/(q[0]-p[0]); return tuple(p[k]+(q[k]-p[k])*f for k in (1,2,3))
while time.time()<t_end:
    if second and t_join and time.time()-t_join>12: second.tick(time.time()-t_join)
    if REMATCH and t_join and jsig is not None: rematch_tick(time.time()-t_join)
    if CORRUPT and t_join and jsig is not None: corrupt_tick(time.time()-t_join)
    if TEAM and t_join and time.time()-t_join>1 and jsig is not None: team_tick(time.time()-t_join)
    if t_join and time.time()-t_join>3 and time.time()-last_host[0]>0.1 and jsig is not None and not 5<=re_step[0]<9:
        last_host[0]=time.time(); host_walk[0]+=0.2
        el=time.time()-t_join; pos=(-10+host_walk[0],40.0,0.0)
        if FIGHT: pos=fight_step(0.1)
        if HIDE: hide_tick()
        if PRIZE: prize_tick(el)
        if CHESTS: chest_tick(el)
        if GROUP: crowd_tick(el)
        if ESCORT: vip_tick(el)
        if ESCORT=="guard" and vips: pos=(-vips[0][0],-40.0,0.0)  # far off: nobody to turn on
        if ARTIFACT:
            artifact_tick(el)
            if art_home: pos=(art_home[0][0]+(9 if art_home[0][0]>art_home[1][0] else -9),art_home[0][1],0.0)
        if os.environ.get("MUTED"): mute_tick(el)
        if os.environ.get("DECOYED"): decoy_tick(el)
        if CLIMBER: pos=climb_tick(el)
        if BREAKERS: breaker_tick(el)
        if BREAKERS=="run" and not RUNNER: pos=(0.0,0.0,0.0)
        if HOST_AT: pos=(HOST_AT[0],HOST_AT[1],HOST_AT[2]+(20 if 20<el<26 and not os.environ.get("CLIMB") and not os.environ.get("DROP") and not os.environ.get("LEDGE") and not os.environ.get("BUILDING") else 0))
        if os.environ.get("BUILDING") in ("tower","leap","leaps","lift","tall","side") and (el<8 or not bot_pos): pos=(HOST_AT[0],HOST_AT[1],0.0)  # begins in the street, as in the game
        if os.environ.get("BUILDING") in ("hay","down","turn","far","pole","rope"):
            # Here on the roof, and then nowhere on the map until the bot has begun where the host was.
            if el<8: pos=(0.0,0.0,8.0)
            elif not bot_pos: pos=(HOST_AT[0],HOST_AT[1],60.0)
        if TUCK and len(tucked)==1 and time.time()-tucked[0][0]>2.5: tucked[0]=(tucked[0][0],tucked[0][1],bot_pos[-1])
        if TUCK and len(tucked)==1 and len(tucked[0])==3 and tucked[0][2]: pos=(tucked[0][2][0],tucked[0][2][1],0.0)
        if TUCK and len(tucked)==1 and time.time()-tucked[0][0]>3: tucked.append(1); print("HOST JUMPS IN TOO"); host_transition(1,tucked[0][1])
        if os.environ.get("HELP") and el>20 and bot_pos:
            if not hosts_help[0]:
                hosts_help[0]=time.time(); hosts_help.append((bot_pos[-1][0]+6,bot_pos[-1][1])); print("STUN the host's player")
                rsend(bytes.fromhex("0a7700073000000100c000010040065a00")+struct.pack("<IIfHfII",0x05c00201,0x05c00001,el+100.4,43,el+100,0,0)+bytes.fromhex("01000800109800000000")
                      +struct.pack("<6h",int(hosts_help[1][0]*100),int(hosts_help[1][1]*100)+150,0,int(hosts_help[1][0]*100),int(hosts_help[1][1]*100),0)+bytes.fromhex("ff8100000000000100")+b"\x01")
            pos=(*hosts_help[1],0.0)
        if time.time()-dodge[0]<3: pos=(pos[0],pos[1],pos[2]+20)
        rsend(b"\x02"+struct.pack("<I",0x05c00001)+b"\x01"+ds1_pos(pos[0],pos[1],-(100+el) if 0<time.time()-stunned[0]<2 else 100+el,pos[2]))
        if ABILITY_MGR!=0x07800001 and not mgr_told[0]:  # its empty list, as after a next match
            mgr_told[0]=True; rsend(b"\x02"+struct.pack("<I",ABILITY_MGR)+b"\x02"+bytes.fromhex("c0400000"))
        if CIVILIANS and not civil[0]:
            civil[0]=True
            for i,(x,y) in enumerate(CIVILIANS): rsend(b"\x12"+struct.pack("<II",0x06000100+i,HOST)+b"\x02\x01"+npc_place(x,y)+b"\0"*24)
        if FIGHT and (bot_pos and bot_pos[-1][3]>2 if os.environ.get("DROP") or os.environ.get("LEDGE") else el>5) and not hunted[0]:
            hunted[0]=True; print("CONTRACT", FIGHT)
            if FIGHT=="stun" or RUNNER: rsend(b"\x02"+struct.pack("<I",0x05c00001)+b"\x02\xb0\x40")  # running
            if FIGHT=="calm": rsend(b"\x02"+struct.pack("<I",0x05c00001)+b"\x02"+bytes.fromhex("923ec6a54e"))  # blended
            if not ASSASSIN: rsend(b"\x02"+struct.pack("<I",0x06400001)+b"\x02"+(contracts([(1,2)],[0x05c00001,0x05c00101,0x05c00201]) if second else contracts([(1,0),(1,2),(1,3)],[0x05c00001,0x05c00101,0x05c00301,0x05c00401]) if os.environ.get("MANY") else contracts([(1,0) if FIGHT=="kill" else (0,1)],[0x05c00001,0x05c00101])))
        if os.environ.get("HUNT") and el>8 and not hunted[0]:
            hunted[0]=True; print("CONTRACT bot -> host")
            rsend(b"\x02"+struct.pack("<I",0x06400001)+b"\x02"+contracts([(1,0)],[0x05c00001,0x05c00101]))
    if t_join and os.environ.get("USED") and bot_pos and jsig is not None:
        if used[0]==0 and time.time()-t_join>14:
            used[0]=1; print("KNIVES at the bot")
            rsend(bytes.fromhex("0a4501070800000100c0000101c0051e00341351e733333340000000400100c005"))
        if used[0]==1 and time.time()-t_join>21 or used[0]==2 and time.time()-t_join>28:
            used[0]+=1; print("SMOKE" if used[0]==2 else "TRIPWIRE BOMB", "on the bot at", bot_pos[-1])
            bits="".join(f"{b:08b}" for b in b"\x01\0")+"000"+"".join(f"{b:08b}" for b in (b"\x0e\x00" if used[0]==2 else b"\x0e\x05")+struct.pack("<hhhI5f",int(bot_pos[-1][0]*200),int(bot_pos[-1][1]*200),256,0x05c00001,*((3.2,3.2,3.0,0.0,0.65) if used[0]==2 else (2.0,2.5,2.5,0.0,0.2))))
            bits+="0"*(37*8-len(bits))
            rsend(b"\x12"+struct.pack("<II",0x07400000+used[0]-1,HOST)+b"\x02"+int(bits,2).to_bytes(37,"big"))
    if t_join and FINISH and not finish_at[0] and bot_pos and time.time()-t_join>14 and jsig is not None:
        finish_at[0]=1; x,y=bot_pos[-1][:2]; at=time.time()-t_join+100; print("KILL another target of the bot at",x+3.5,y)
        who=0x05c00101 if FINISH=="own" else 0x05c00401
        rsend(bytes.fromhex("0a7700073000000100c000010040065a00")+struct.pack("<IIfHfII",who,0x05c00301,at+.4,43,at,0,0)+bytes.fromhex("00000705149000000000")
              +struct.pack("<6h",int(x*100+230),int(y*100),0,int(x*100+350),int(y*100),0)+bytes.fromhex("ff8100000000000100")+b"\x01")
        rsend(b"\x02"+struct.pack("<I",0x06400001)+b"\x02"+contracts([(1,0),(1,2),(1,3),(1,2,4.98),(3,2,4.98)],[0x05c00001,0x05c00101,0x05c00301,0x05c00401]))
    if t_join and os.environ.get("RESYNC") and not resynced[0] and time.time()-t_join>26 and jsig is not None:
        resynced[0]=True; print("ASK for a resync"); resync()
    if t_join and os.environ.get("CHASE") and not chased[0] and time.time()-t_join>14 and jsig is not None:
        chased[0]=time.time(); print("CHASE the bot from", bot_pos[-1:])
        rsend(bytes.fromhex("0a7400073000000100c0000100400649000100c005")+struct.pack("<I",0x05c00101))
    if t_join and os.environ.get("STUN") and not stunned[0] and time.time()-t_join>15 and jsig is not None:
        stunned[0]=time.time(); print("STUN the bot")
        rsend(bytes.fromhex("0a7600070200000100c0000100c0052800")+struct.pack("<I",0x05c00101)+bytes.fromhex("2b00")+struct.pack("<f",100+time.time()-t_join)+bytes.fromhex("0000000000000000"+("3040" if os.environ["STUN"]=="hack" else "0100")+"080010980000000052f83010000072f9ff0f0000ff8416000000000100"))
    # STREAK=1: five stuns in a row, which bring the bot its loss streak.
    if t_join and os.environ.get("STREAK") and streak_hits[0]<5 and time.time()-t_join>9+1.5*streak_hits[0] and jsig is not None:
        streak_hits[0]+=1; print("STUN the bot again")
        rsend(bytes.fromhex("0a7600070200000100c0000100c0052800")+struct.pack("<I",0x05c00101)+bytes.fromhex("2b00")+struct.pack("<f",100+time.time()-t_join)+bytes.fromhex("00000000000000000100080010980000000052f83010000072f9ff0f0000ff8416000000000100"))
    if stunned[0] and os.environ.get("REVIVE") and not helped[0] and time.time()-stunned[0]>2:
        helped[0]=1; print("HELP the bot up")
        rsend(bytes.fromhex("0a7a00073000000100c0000100400660000100c005")+struct.pack("<I",0x05c00101)+bytes.fromhex("02000001"))
    if contested[0] and contested[1]==b"" and len(contested)==2 and time.time()-contested[0]>0.2:
        contested.append(1)
        contested[1]=struct.pack("<I",0x05c00101)+bytes.fromhex("2b00")+struct.pack("<f",100+time.time()-t_join)+bytes.fromhex("0000000000000000010008001098000000002b00a041a40119007f42a401ffada1000000000100")
        rsend(bytes.fromhex("0a7600070200000100c0000100c0052800")+contested[1])
    while verdicts and time.time()-verdicts[0][0]>(6.5 if verdicts[0][1][18]==0x26 else 0.45):  # the real host answers a hit after 0.45 s, a poison when it works
        a=verdicts.pop(0)[1]
        if contested[1]:  # as recorded: the kill counts as contested (8), the stun is called off (4)
            v,back=contested[1],contested[0]; contested[1]=b""
            rsend(bytes.fromhex("0a7700073000000100c000010040065a00")+struct.pack("<I",0x05c00101)+a[:4]+a[6:10]+a[4:]+b"\x08")
            rsend(bytes.fromhex("0a7700073000000100c000010040065a000100c005")+v[:4]+v[6:10]+v[4:]+b"\x04")
            continue
        rsend(bytes.fromhex("0a7700073000000100c000010040065a00")+struct.pack("<I",0x05c00101)+a[:4]+a[6:10]+a[4:]+b"\x01")
    if t_join and os.environ.get("POISON") and not poisoned and time.time()-t_join>14 and jsig is not None:
        poisoned.append(struct.pack("<I",0x05c00101)+bytes.fromhex("2b00")+struct.pack("<fIf",500,0,506.5)+bytes.fromhex("26000090109000000000370967080000700868080000ff8100000000000100")); poisoned.append(time.time())
        print("POISON the bot"); rsend(bytes.fromhex("0a7700070200000100c0000100c0052800")+poisoned[0])
    if len(poisoned)==2 and time.time()-poisoned[1]>6.5:
        poisoned.append(1); print("the poison works")
        rsend(bytes.fromhex("0a7700073000000100c000010040065a000100c005")+struct.pack("<If",0x05c00101,506.5)+poisoned[0][4:]+b"\x01")
    if t_join and not os.environ.get("NOKILL") and not killed[0] and time.time()-t_join>9 and jsig is not None:
        killed[0]=True; print("KILL the bot")
        expect[0]=0
        hit=bytes.fromhex("2b00e1ca804300000000000000000d040104149000000000370967080000700868080000ff8100000000000100")
        rivals=os.environ.get("RIVALS")
        said=lambda by,at,ok: rsend(bytes.fromhex("0a7700073000000100c000010040065a00")+struct.pack("<I",by)+struct.pack("<I",0x05c00101)+bytes.fromhex("9c048143")+hit[:2]+struct.pack("<f",at)+hit[6:]+ok)
        if rivals=="2": rsend(bytes.fromhex("0a7700070200000100c0000300c0052800")+struct.pack("<I",0x05c00101)+hit[:2]+struct.pack("<f",250)+hit[6:])
        if rivals in ("1","2"): said(0x05c00001,250,b"\x01"); said(0x05c00301,250,b"\x04")  # two hits in the same moment, one counts
        elif rivals=="3":  # none counts, as for somebody the host has dead already
            for at in (250,251,252):
                rsend(bytes.fromhex("0a7700070200000100c0000100c0052800")+struct.pack("<I",0x05c00101)+hit[:2]+struct.pack("<f",at)+hit[6:]); said(0x05c00001,at,b"\x04")
        elif os.environ.get("VERDICT"): rsend(bytes.fromhex("0a7700073000000100c000010040065a000100c005")+struct.pack("<I",0x05c00101)+bytes.fromhex("9c048143")+hit+b"\x01")
        else: rsend(bytes.fromhex("0a7700070200000100c0000100c0052800")+struct.pack("<I",0x05c00101)+hit)
    if killed[0] and os.environ.get("FINISHED") and not body_done[0] and time.time()-t_join>13:
        body_done[0]=1; at=time.time()-t_join+100; print("FINISH the bot's body")
        rsend(bytes.fromhex("0a7a00070200000100c0000100c0052800")+struct.pack("<IHfII",0x05c00101,43,at,0,0)+bytes.fromhex("06800800101000000000")
              +struct.pack("<6h",130,0,0,0,0,19)+bytes.fromhex("ff8100000000000100"))
    if killed[0] and os.environ.get("REFUSE") and not refused[0] and time.time()-t_join>9.5:
        refused[0]=True; print("REFUSE that kill")
        rsend(bytes.fromhex("0a7700073000000100c000010040065a000100c005")+struct.pack("<I",0x05c00101)+bytes.fromhex("9c048143")+hit+b"\x04")
    try: d,a=s.recvfrom(4096)
    except socket.timeout:
        if t_join and not migrated and time.time()-t_join>4:
            migrated=True
            for call in (0x3a,0x3b): rsend(b"\x11"+struct.pack("<HIII",call,0x00c00003,0x0a000101,HOST)+bytes.fromhex("04010000000100c000"))
            for i in range(int(os.environ.get("CROWD","1"))): handed[0x06000018+i]=[0x3f+i,3+i%3,0,0]
            rsend(bundle([b"\x11"+struct.pack("<HIII",0x3f+i,HOST,0x06000018+i,JOINER)+bytes([3+i%3])+bytes.fromhex("010000000200c000")
                          for i in range(int(os.environ.get("CROWD","1")))]))
        continue
    peer=a
    for p in parse(d):
        if p["vp"]==0x51:
            print("PROBE", p["pl"].hex()); send(pkt(5,0,0,0,0,b"\x01"+struct.pack("<I",9508)+p["pl"][5:9]+b"\0"*4,vp=0x51)); continue
        t,f=p["t"],p["f"]
        if p["size"]>1000: print("TOO BIG for the game, ignored:", p["size"]); continue
        if t==0 and not f&1:
            send(pkt(0,9,0,0,0,csig=HOSTSIG))
        elif t==0 and f&1:
            print("SYN-ACK from bot csig %08x"%p["csig"]); 
            send(pkt(1,14,SESS,p["csig"],rel,b"\0"+struct.pack("<III",8,HOST,JOINER),csig=HOSTSIG)); rel+=1
            rsend(bundle([bytes.fromhex("01")+b"\x01"+struct.pack("<II",JOINER,HOST),
                bytes.fromhex("130f00")+struct.pack("<II",JOINER,HOST)+b"\x02"+b"\0"*8,
                bytes.fromhex("110f00")+struct.pack("<III",HOST,JOINER,JOINER)+bytes.fromhex("0300000000")]))
            rsend(bundle([bytes.fromhex("12")+struct.pack("<II",g,HOST)+b"\x02"+bytes.fromhex("0101000000feff3f00") for g in gens]
                         +[bytes.fromhex("12")+struct.pack("<II",0x04800003,HOST)+b"\x02\x01", bytes.fromhex("12")+struct.pack("<II",0x06400001,HOST)+b"\x02\x01",
                           bytes.fromhex("12")+struct.pack("<II",0x06800001,HOST)+b"\x02\x01", bytes.fromhex("12")+struct.pack("<II",0x05c00001,HOST)+b"\x02\x01"]))
            if REMATCH: rsend(newobj(0x04c00001))
            if TAKEN: rsend(skins_used((TAKEN,0x05c00001)))
            if BREAKERS: make_breakers()
        elif t==1 and not f&1:
            jsig=p["csig"]; jsess=p["sess"]; print("CONNECT from bot sess %02x sig ok %s"%(p["sess"], p["sig"]==HOSTSIG))
            send(pkt(1,9,SESS,jsig,p["seq"],b"\0"))
        elif t==1: print("CONNECT-ACK from bot", p["pl"].hex())
        elif t==2 and f&1: pass
        elif t==2:
            if f&2: send(pkt(2,9,SESS,jsig,p["seq"],frag=p["frag"]))
            pl=p["pl"]; data=pl[1:] if pl[0]==0 else zlib.decompress(pl[1:])
            for m in unframe(data): dump("R",m); handle(m)
        elif t==4 and f&4: send(pkt(4,9,SESS,jsig,p["seq"]))
        elif t==3: print("DISCONNECT"); send(pkt(3,9,SESS,jsig,p["seq"]))
if stunned[0]:
    neg=[a-stunned[0] for a,n in signs if n]; print("ACTING frames %d, from %.2f to %.2f s after the stun"%(len(neg), neg[0] if neg else 0, neg[-1] if neg else 0))
if second: second.report()
types={}
for m in got: types[m[0]]=types.get(m[0],0)+1
if vip_far: print("VIP FAR", round(max(vip_far[80:] or [99]),1), "m at most,", round(sum(vip_far[80:])/max(1,len(vip_far[80:])),1), "on average")
if bot_pos: print("BOT BODY first", bot_pos[0], "last", bot_pos[-1], "frames", len(bot_pos))
if bot_pos: print("BOT BOX", *(round(max(abs(p[k]) for p in bot_pos),1) for k in (0,1)))
big=[(a,b) for a,b in zip(bot_pos,bot_pos[1:]) if ((a[0]-b[0])**2+(a[1]-b[1])**2)**.5>6.5*max(b[2]-a[2],0.05)+0.1]
print("JUMPS", len(big), big[:4], "clock steps back", sum(b[2]<=a[2] for a,b in zip(bot_pos,bot_pos[1:])))
if HOST_AT and bot_pos: print("DISTANCE to host over time", [round(((p[0]-HOST_AT[0])**2+(p[1]-HOST_AT[1])**2)**.5) for p in bot_pos[::20]], "heights", [p[3] for p in bot_pos[::20]])
print("message types from bot:", {hex(k):v for k,v in types.items()})
