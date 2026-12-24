# Protocol notes

Everything here was verified against traffic recorded from the PC client (v1.03) unless marked
*inferred*.

## Bootstrap

`GET /OnlineConfigService.svc/GetOnlineConfig?onlineConfigID=31ba374e5cb44188b8372a39ebd93c4b&target=client`
returns a JSON array of `{"Name", "Values"}`. The client uses `SandboxUrl`
(`prudp:/address=IP;port=21056`) and `NatServer1/2` (`"IP PORT"`).
The Xbox 360 build uses `onlineConfigID 36f6c0bc8f744cb1acd37589163761b9`, access key `43aSUyif`.

## PRUDP v0

`src vport | dst vport | type | flags<<3 | session | signature u32 | seq u16 | [conn sig u32 (SYN/CONNECT)] | [fragment u8 (DATA)] | [size u16 if HAS_SIZE] | payload | checksum u8`

- Types: SYN 0, CONNECT 1, DATA 2, DISCONNECT 3, PING 4. Flags: ACK 1, RELIABLE 2, NEED_ACK 4, HAS_SIZE 8.
- Checksum: `(sum(access key bytes) + sum(bytes of the u32 sum of all LE words) + sum(trailing bytes)) & 0xff`. PC key `rsp8iTUt`.
- Payload: RC4 with key `CD&ML`, re-keyed for every packet. First plaintext byte is the
  compression ratio (0 = raw, otherwise zlib).
- Server connection signature on the wire: `0x00bc614e`. The game opens a second connection from
  the same UDP port (different vport and session) for the "Tracking" account.
- Acks have flags = ACK only. Server messages that fit one packet use NEED_ACK|HAS_SIZE; fragmented
  ones add RELIABLE and use a separate sequence counter. Fragment ids run 1..n with the last one 0.

## Login

- User key: MD5 applied `65000 + pid % 1024` times to `UbiDummyPwd`. Real credentials travel in
  clear text inside `UbiAuthenticationLoginCustomData {username, "", password}` (10.2 LoginEx).
- Ticket: `RC4(key, sessionKey[16] + targetPid + buffer(inner)) + HMAC-MD5(key, ciphertext)`.
- Secure CONNECT payload: `buffer(inner ticket) + buffer(RC4(sessionKey, pid, cid, check) + HMAC)`;
  reply `buffer(u32 check + 1)`.

- The built-in "Tracking" account (PID 105) uses the password `JaDe!` instead.

## Relay

Each player gets a relay URL `prudp:/address=IP;port=31000+n;sid=15;type=3;PID=..;RVCID=..`. A datagram
arriving on player X's port from player Y's registered address is forwarded to X from Y's own relay port.
Seen in captures only for the `5151 05...` peer probes.

## RMC

Request `u32 size | proto|0x80 (0x7f -> u16 id) | u32 call | u32 method | params`.
Response `u32 size | proto | 1 | u32 call | u32 method|0x8000 | data`; error `... | 0 | u32 code | u32 call`.

## Services

| Proto | Methods used |
|---|---|
| 3 NATTraversal | 1 RequestProbeInitiation(urls); server sends 2 InitiateProbe(url) to targets |
| 10 Authentication | 1 Login("Tracking"), 2 LoginEx, 3 RequestTicket |
| 11 SecureConnection | 1 Register(urls), 4 RegisterEx(urls, login data) -> (result, pid, public url) |
| 14 Notification | server -> client `(source, type, p1, p2, string, p3)`; types 1001 friend request, 3001 joined session, 5001 presence, 7005 invitation, 7012 session message (to everyone in the session, the sender too) |
| 20 Friends | 3 AddFriendWithDetails, 5 Accept, 12 GetDetailedList(relationship, reversed) |
| 24 PersistentStore | 4 GetItem(group, "gamesettings_c16233.cxb") -> buffer |
| 42 GameSession | 1 Create, 2 Update, 5 Leave, 6 Get, 7 Search, 8 AddParticipants, 9 Remove, 11 GetParticipants, 14 GetInvitationsReceived, 17 AcceptInvitation, 21 RegisterURLs, 22 Join, 23 Abandon, 24 sessions of participants |
| 108 Stats | 2 Write(boards), 3 Read(boards, names) |
| 113 Game settings | 6 constants, 7 find settings file |
| 7003 Wallet | 4 AddCredits(amount) -> balance, 6 GetBalance, 10 Purchase(qty, item, price) -> (ok, balance), 11 GetBoughtItems -> list<u32 item, u64 when> |

Others (23, 29, 31, 33, 35, 39, 109, 111, 120, 142, 143, 5002-5008, 7100) are informational and
answered with the shapes recorded from the original service.

### Stats (108)

Write entry: `u8 stat | i32 value | u32 meta[4] | string | u8 kind | u8 method`.
Methods: 0 add, 2 replace, 3 keep max (verified across three matches); 1 *inferred* subtract.
Read returns per player `pid, name, list<board{id, u64 0, list<stat{u8 id, current, u8 1, block, block}>, datetime}>`.

### Matchmaking (*inferred*)

Search sends `(type, queryId, attrs)`. Attributes `0x6c` and `0x70` behave as upper bounds; all
others must match exactly. Sessions with no free public slot are skipped.
Known attributes: 3 = public slots (8, or 0 in a private match), 4 = private slots, 7 and `0x6e` = 1 in a private match,
`0x65` = map id, `0x74` = playlist id (0 to 6), `0x75` = game mode id: 1 Easy Deathmatch, 2 Chest Capture, 4 Wanted,
6 Assassinate, 7 Escort, 9 Deathmatch, 12 Manhunt, 14 Artifact Assault, 15 Steal, 16 Corruption.
Board 1 stat 1 is the total XP; the game derives level and prestige from it (level table in the game
settings file, last level = M XP, prestige = XP / M - 1 above it). Stat 14 repeats the prestige.
The client computes XP and credits itself; the server only stores what it is told.
