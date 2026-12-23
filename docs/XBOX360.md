# Xbox 360: multiplayer executable map and community patch

This covers `mp_scimitar_final_engine.xex` (the multiplayer executable on the Assassin's Creed
Revelations disc, title ID `55530879`) with **title update 3** applied (`TU3`, XEX version
0.0.5.3, internal build path `d:\assassin\238\tu4\...`). All addresses are virtual addresses in the
TU3 image (load address `0x82000000`).

Nothing from the game is stored in this repository. You rebuild the image from your own disc dump
and title update with the tools below, and the community patch holds only our own bytes.

## Rebuilding the image (tools/x360)

```sh
pip install cryptography capstone pefile xxhash
git clone https://github.com/kyz/libmspack
gcc -O2 -fPIC -shared -Ilibmspack/libmspack/mspack -o tools/x360/liblzxwin.so \
    tools/x360/lzxwin.c libmspack/libmspack/mspack/lzxd.c
python3 tools/x360/build_mp_image.py "<dump>/00007000/B5DEB48F145A4BB336C6.data" \
    "<dump>/tu00000003_00000000" work/
```

Only `Data0000` and `Data0015` of the Games-on-Demand dump are read. Every stage is checked
against known SHA-1 hashes (base XEX, TU delta, base image, TU3 image, TU3 header).

For analysis: `analyze.py` builds the function list (from `.pdata`), string/data cross-references
and the call graph; `imports.py` names the import thunks using Xenia's export tables; `q.py` gives
`dis()`, `strrefs()`, `callees()`, `xcallers()` and `tree()` helpers.

| Tool | What it does |
|---|---|
| `xexlib.py` | XEX2 headers, retail AES, LZX via `liblzxwin`, GOD and STFS readers |
| `xexpatch.py` | applies an XEXP delta (port of Xenia's `ApplyPatch`, verifies every block hash) |
| `build_mp_image.py` | dump + TU → `mp_base.img`, `mp_tu3.img`, `mp_tu3_hdr.bin` |
| `make_patch.py` | writes the XeniOS/Xenia patch file for a given server address |

## How the 360 build finds and logs into the service

1. **Command line.** `0x82438340` (game init) parses options from a built-in string
   `/pausetimeofday /onlineconfig:36f6c0bc8f744cb1acd37589163761b9,43aSUyif` (at `0x8200c0a8`), then
   the process command line, then `XamLoaderGetLaunchData` (any launch data that does not start
   with `CDX1` is parsed as more options). Parser: `0x82435458`. Useful options it knows:
   `onlineconfigid`, `OnlineConfig`, `localgamemodes`, `useonlinedebugoutput`, `invitemessage`,
   `userindex`, `launchedfromotherexec`, `uplaypassportstatus`, `gamemode`, `enablewhiteroom`.
   `43aSUyif` is very likely the 360 PRUDP access key (the PC pair is `…,rsp8iTUt`, which we
   verified as the PC checksum key). Unverified until we have a 360 capture.
2. **Online config.** `JobPopulateConfigX360` (vtable `0x82213d64`, ctor `0x83408070`). Its GetHost
   step `0x8340cea0` checks a "use LSP" byte (`this+0x1f8`):
   - LSP on (retail): enumerate Xbox Live title servers named `UBILSP1` for service ID
     `0x555307EF` (`XTitleServerCreateEnumerator`, XLiveBase message `0x58039`, item size `0xD0`),
     `XNetServerToInAddr` + `XNetConnect` (`JobGetLSPTunnel`, `0x8340b018`..`0x8340c8c8`), then
     `SetLSPHost` (`0x834013b8`) writes `a.b.c.d:1007` as the HTTP host.
   - LSP off: go straight to GetHttp with the static host `onlineconfigservice.ubi.com`
     (literal at `0x822150d0`).
   GetHttp (`0x8340d428`) requests
   `http://<host>/OnlineConfigService.svc/GetOnlineConfig?onlineConfigID=<id>&target=client`.
   The host resolver (`0x833bd988`) tries `inet_addr` first, special-cases `localhost`, and only
   then calls `XNetDnsLookup`, so an IPv4 literal needs no DNS.
3. **Config keys read on 360:** `SandboxUrlX360`, `TrackingSandboxURLX360`, `XLSPID`; station URLs
   carry `serviceid`, `servername`, `xnaddr`, `xnkey`, `xnkid`, `RVCID`, `PID`, `CID`, `sid`, `type`.
4. **Login.** `JobLSPLogin` (ctor `0x8341c228`). A static byte at `0x837c7420` (1 on disc, never
   written by code) selects the path:
   - 1: QueryLSPAddress (`0x8341c150`) looks up the LSP by the `serviceid`/`servername` in the
     sandbox URL, then RVLogin through the tunnel.
   - 0: RVLogin (`0x8341b9d8`) straight to the `address` of the sandbox URL.
   Credentials are built in the ctor: principal `DummyLSP@quazal.com`, password `LSP PASSWORD`,
   host `DummyLSPclient.quazal.com`, plus the player's XUID formatted with `%I64d`. Login custom
   data is `XboxUserInfo` / `XboxUserInfoEx` (`{u64 xuid, string}`, probably the gamertag)
   instead of the PC's `UbiAuthenticationLoginCustomData`. The exact field order in the login
   request still needs a 360 capture.

## The community patch

`patches/x360/55530879 - Assassin's Creed Revelations (MP community server).patch.toml` is a
standard Xenia/XeniOS patch file (title `55530879`, module hash `79544EBBFCE37178`; the raw-image
hash `9DE6130976438B7D` is listed too in case a build hashes before rewriting import thunks; check
the `Module Hash` line in the emulator log). It has two mutually exclusive entries:

| Entry | Host |
|---|---|
| Offline Server (built-in) | `127.0.0.1` - the server embedded in the emulator |
| Community server | any IPv4[:port], regenerate with `make_patch.py --server` |

Each entry writes three things:

| Address | Original | Patched | Effect |
|---|---|---|---|
| `0x8340cec0` | `beq cr6, 0x8340cf6c` (`419a00ac`) | `b 0x8340cf6c` (`480000ac`) | online config over plain HTTP, no LSP |
| `0x837c7420` | `01` | `00` | RV login goes to the sandbox URL address directly |
| `0x822150d0` | `onlineconfigservice.ubi.com` | your host (≤27 chars) | where the config is fetched |

The server answers `SandboxUrlX360` and `TrackingSandboxURLX360` alongside the PC keys.

**Consoles.** A stock console only runs title updates signed by Microsoft, so an unsigned
community TU cannot load there. On a modded console the same three writes can be applied with a
patch loader, or baked into a rebuilt XEX by the user from their own files. Not done yet.

## What the 360 build does differently from PC (affects the server and XeniOS)

* **Matchmaking and sessions are Xbox Live, not Quazal.** The 360 build has `MatchmakingServiceLive`
  and `TaskLive_*` (create/search/join/leave/start/end/migrate sessions, QoS, invites) instead of
  the PC's `MatchMakingServiceRDV2` / GameSession protocol. It calls XGI messages `0xB0010` create,
  `0xB0011` delete, `0xB0012` join, `0xB0013` leave, `0xB0014` start, `0xB0015` end, `0xB0016`
  search, `0xB0018` modify, `0xB001B` search-by-ID, `0xB001D` get details, `0xB001E` migrate host
  (names per Xenia Canary's netplay branch). So on 360 our server only does login, friends,
  stats, storage and game settings; lobbies need an XSession service in the emulator, which the
  netplay branch of Xenia Canary already implements against a small web API.
* **Peers address each other with XNADDR + key** (`xnaddr`, `xnkey`, `xnkid` in station URLs) and
  connect through `XNetXnAddrToInAddr` / `XNetRegisterKey`. PC peers use plain IP:port. PC/360
  cross-play would need the server or emulator to translate these.
* **Login** uses the Xbox identity (XUID) through the LSP-style account above.
* **Online config** is fetched through the LSP tunnel on port 1007 unless the patch turns it off.
* `localgamemodes` makes the game read `game:\multi\globalparams.xml`, `gamemodes.xml`,
  `onlineconfig.xml`, `playlistconfig.xml`, `leaderboardscfg.xml` and
  `gamemode<mode>_<n>.xml` locally instead of downloading game settings. The disc has none of
  these files; the format is still to be worked out (it may be the XML form of the
  `gamesettings_c16233.cxb` blob).

## Generic XeniOS work this needs (no ACR code)

* XLiveBase `0x58039` title-server enumeration (only needed if the patch is not used).
* XSession (XGI `0xB0010`..`0xB001E`) and QoS, as in Canary's netplay branch.
* XNADDR ↔ IP mapping for `XNetXnAddrToInAddr` / `XNetServerToInAddr`, and loopback reaching the
  embedded `acr_core` server.

## Session directory (stands in for Xbox Live matchmaking)

The server answers `GET /xlive/session/<verb>?...` on the online config port. An emulator or runtime
turns the game's XSession calls into these requests. Fields are hex or decimal text.

| Verb | Fields | Meaning |
|---|---|---|
| `create` | `id` (XNKID, 16 hex), `info` (XSESSION_INFO, 120 hex), `nonce`, `flags`, `pub`, `priv`, `filled`, `ctx`, `props` | host opens a session |
| `update` | `id` and any field, also `qos` (the host's QoS data) | host changes it; an empty update is the heartbeat (60 s) |
| `delete` | `id` | host closes it |
| `get` | `id` | one `key=value&...` line |
| `search` | `max`, `ctx` (`id:value,...`) | sessions with a free public slot whose contexts match, one per line |

Only the address that created a session can change it. The property rules of the game's search
aren't applied yet. Tried with two copies of the 360 build: the second found and joined the first.

## Open items

* In-game "Offline Server" menu. Menus are Scaleform (Flash) movies stored in the forge files
  (`game:\multi\Data360.forge` etc.) driven by `MultiplayerMenuManager` / `OnlineMenuController`.
  Adding an entry means editing the movie and handling its `FSCommand` in a small code cave.
  Until then the choice lives in the emulator's patch list.
* A 360 capture against our server to confirm the access key, login fields and byte order.
