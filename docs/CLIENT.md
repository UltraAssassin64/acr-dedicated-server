# PC client: injector and launcher

The `client/` folder builds two Windows programs that let the PC game reach a community server
without any third-party tools:

| File | What it does |
|------|--------------|
| `dinput8.dll` | The injector. Windows loads it into `ACRMP.exe` in place of DirectInput. It answers the game's Ubisoft launcher (Orbit/Uplay) calls itself and sends the game's server lookup to your server. Everything DirectInput is forwarded to the real system DLL. |
| `acr-launcher.exe` | Installs and updates the client files from a server, checks `ACRMP.exe`, writes `acr-client.ini`, and starts the game. |

Both are our own code (MIT), written from the game's import table and call sites. Nothing from
Animus Network or Ubisoft is included.

> **Status: v0.1, not yet run against the real game.** The injector passes a test with a stand-in
> game that calls every import the way `ACRMP.exe` v1.03 does (see "Testing"), on Windows in CI.

## For players

You need the game installed and `ACRMP.exe` v1.03 in its folder. Store copies no longer include
`ACRMP.exe`; if you used the Animus Network launcher, it already downloaded it for you.

1. Copy `acr-launcher.exe` into the game folder (for example `G:\Games\Assassin's Creed Revelations`).
2. Double-click it. It asks for the server address (what the server's owner gave you, such as
   `203.0.113.5` or `https://example.org/acr/client/`), then a user name and password for that
   server. The account is created the first time you log in; do not reuse a real password, the
   file is plain text.
3. It downloads the server's client files, keeps any file it replaces (Animus's `dinput8.dll` becomes
   `dinput8.dll.acr-backup`), and starts the game. Next time, double-clicking just updates and plays.

Commands, for a command prompt in the game folder:

```
acr-launcher setup <server> [--user NAME --password PASS]   switch to (or set up) a server
acr-launcher play [-- arguments for ACRMP.exe]                update and start the game
acr-launcher update | verify | uninstall
```

`uninstall` removes our files and restores the ones we replaced; your saves stay in `acr-saves\`.
Switching servers is `setup` with the new address: like the Animus launcher's server list, the
server you choose decides what goes into `acr-client.ini`.

Multiplayer progress the Animus emulator kept in `orbit\saves` is copied into `acr-saves\` the first
time the injector runs.

## For server operators

Put the files players should get (at least `dinput8.dll` from a release) in a folder and set it in
`acr-server.ini`:

```ini
client_files_dir = client-files
client_server_name = My community server
```

The server then publishes them at `http://<public_ip>/acr/client/` with a generated
`manifest.txt` (SHA-256 and size of every file). Players run `acr-launcher setup <public_ip>`.
The launcher writes your `public_ip` (or `client_server_host`) into each player's `acr-client.ini`.

To host the files somewhere else (any static web host), run
`python3 tools/make_client_manifest.py <folder> --host <your server address>` and upload the folder;
players use the full URL of `manifest.txt`.

A server that publishes no client files still works: `acr-launcher setup <address>` then just points
the injector already in the game folder at that address.

### Ubisoft files

Do not publish Ubisoft's files (`ACRMP.exe`, `.forge` data, the game-settings file) unless you have
the right to. The manifest separates them on purpose: our own files are `file` lines; anything
else must be a `game_file` line, which the launcher only downloads when the player says yes (or
passes `--get-game-files`). The server refuses to publish `.exe` and `.forge` files from
`client_files_dir`; add a `game_file` line through `client_manifest_extra` if you really host one.
The launcher recognises `ACRMP.exe` v1.03 by its SHA-256
(`a3e6d2bf77387bba3e79658c3df9f37f40636234121575da93bc427aac4b6be6`) and warns about other builds.

## Offline mode

If the server in `acr-client.ini` does not answer when the game starts, the injector runs the
community server itself, inside the game, on `127.0.0.1`, and sends the game there. You log in,
matchmake and play custom matches the same way, with no internet connection.

- It only starts when the configured server does not answer within `[Offline] ProbeTimeoutMs`
  (2 seconds by default). With `Mode=off` nothing extra runs; `Mode=always` skips the check.
- Copy the game's rules file (`gamesettings_c16233.cxb`, or a modified one such as the 1-player
  test file) into `acr-offline\` in the game folder. Matches do not load without it.
- Accounts and stats live in `acr-offline\`; the built-in server logs to `acr-offline\server.log`.
- Bots are not in yet: offline matches need the 1-player rules file for now.
- Your firewall may ask about `ACRMP.exe` the first time; the server only listens on `127.0.0.1`.
- Port 80 is often taken on Windows, so the built-in server answers the game's config request on
  port 21080 and the injector moves the game's connection there.

## acr-client.ini

Written by the launcher; see `client/acr-client.ini.example` for every key. The important ones:

```ini
[Server]
Host=203.0.113.5                          ; where the game's online services go
RedirectHosts=onlineconfigservice.ubi.com ; host names sent to Host
[Account]
Username=...
Password=...
```

The injector logs to `acr-client.log` in the game folder.

`[Bots] Test=1` is the first bot experiment: when this machine hosts a match, the injector adds one
extra character owned by the host about two seconds after the host's own character appears, puts
it on the other team and gives it a character. It does not move yet. The game's own functions do
the work, in the same order the game uses for a real player (see `client/injector/game_sites.h`).
Only use it offline or on your own server.

`[Debug] Probe=1` turns on research logging used for bot development: the injector hooks a few
ACRMP.exe v1.03 functions (player, character and NPC creation, team and character picks) and logs
each call with its caller addresses. Every hook checks the original bytes first and is skipped if
they differ. It changes game code in memory, so keep it off when playing on servers that run
PunkBuster checks.

## How the injector works

Findings from `ACRMP.exe` v1.03 (PC), the base for everything above:

- **Imports.** The game imports 22 functions from `ubiorbitapi_r2_loader.dll` (Ubisoft's Orbit
  client, C++ classes in `mg::orbitclient`), 3 from `uplay_r1_loader.dll` (`UPLAY_Init`,
  `UPLAY_Quit`, `UPLAY_ACH_Write`, all `__cdecl`, non-zero = success) and `getaddrinfo` /
  `gethostbyname` from `WS2_32.dll`. It loads `dinput8.dll` at startup, which is how the injector
  gets in. The injector rewrites those import-table entries to point at its own functions.
- **Orbit calling convention.** All Orbit functions are `__thiscall` members. The game owns the
  `OrbitClient` object (4 bytes; it calls the constructor itself) and receives `SavegameInfo` lists
  as arrays of 4-byte objects. Requests take a request id and a listener: an interface with one
  virtual function in slot 0. The game sets a "pending" flag, makes the request, and loops on
  `Update()` + `Sleep(1)` until the listener clears it, so answering inside the request works.
- **Listener signatures** (from the game's handlers, `ret N` and field sizes):
  login `(id, const char* account, const wchar_t* password, const char* cdKey)`;
  save list `(id, SavegameInfo* list, count)`; reader / writer `(id, saveId, object)`;
  read / write `(id, bytes)`; remove `(id, bool)`.
- **Start-up checks.** `GetInstallationErrorNum()` must return 0, and `StartLauncher()` must return
  `false`: `true` means "the launcher will restart the game" and the game exits.
- **Single player switch.** The menu entry calls `StartProcess` with `ACRSP.exe` and arguments
  such as `/launchedfromotherexec /lostliveconnection`; the injector starts it with `CreateProcess`.
- **Server lookup.** The only host name the game resolves is `onlineconfigservice.ubi.com` (HTTP,
  port 80). The server's answer lists every other address, so redirecting that one name is enough.
  `GetProcAddress` lookups of the resolver functions are redirected too.
- **CPU affinity.** Like the Animus injector, ours keeps the game off CPU 0 (`[Fixes] CpuAffinity`).

### Not replicated yet

The Animus injector also patches game code in ways we have not needed or studied yet:

- a NAT-type detection fix ("Test4") and a NAT check address fix;
- IPv6 station URLs (lets players behind IPv6-only paths connect peer to peer);
- in `ACRSP.exe`, re-enabling the MULTIPLAYER menu entry (it starts `ACRMP.exe`);
- frame-rate limiter and controller fixes.

If players cannot see or join each other, these are the first suspects; our server's relay is the
fallback for players who cannot connect directly.

## Building

32-bit only, like the game.

```sh
# Visual Studio
cmake -S client -B build-client -A Win32
cmake --build build-client --config Release
# MinGW from Linux (also builds the mock game)
cmake -S client -B build-client -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/mingw-i686.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build-client
```

CI builds both and uploads `acr-client-Windows` (MSVC build, no runtime needed).

## Testing

`client/tests/mock_game.cpp` is a stand-in for `ACRMP.exe`: it imports the same Orbit, Uplay,
WinSock and DirectInput functions (the Orbit and Uplay DLLs next to it fail the test if they are
ever reached) and calls them the way the game does: login, save write/list/read/remove including the
Animus save import, Uplay, the hostname redirect through the import table and `GetProcAddress`,
and a real `DirectInput8Create`. On Windows:

```powershell
client/tests/run_mock_game.ps1 -MockDir build-client/mockgame -Injector build-client/dinput8.dll
```
