# acr-dedicated-server

A community replacement for the online services of **Assassin's Creed Revelations** multiplayer,
written from scratch in C++17 after Ubisoft shut the official servers down.

It reimplements the Quazal Rendez-Vous backend the game talks to: login, matchmaking, parties,
friends, player stats/XP, the credits wallet and the game-settings download. Matches themselves are
peer-to-peer between players, exactly as with the original service.

> **Status: v0.1, early.** Every request the PC client made in our recorded sessions has a handler,
> and a scripted two-player client passes login, friends, matchmaking, end-of-match and store tests.
> It has **not** been played against the real game yet. Expect rough edges; bug reports with logs
> (`-v`) are very welcome.

## Goals

1. A standalone dedicated server anyone can build and host.
2. An embeddable library (`acr_core`) so Xbox 360 emulators can host or reach a server.
3. PC and Xbox 360 (emulated, final title update) players on the same server, if the builds turn
   out to be match-compatible.

## Building

Requirements: CMake 3.16+, a C++17 compiler, zlib.

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build                               # unit tests
python3 tools/integration_test.py build/acr-dedicated   # two scripted players against a live server
```

On Windows, get zlib with vcpkg (`vcpkg install zlib:x64-windows`) and pass
`-DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake`.

## Running a server

```sh
cp config/acr-server.ini.example acr-server.ini     # set public_ip
./build/acr-dedicated -c acr-server.ini            # add -v for a packet-level log
```

Open these ports (UDP unless noted):

| Port  | Service |
|-------|---------|
| 80 TCP | Online config (the game's bootstrap request) |
| 21056 | Authentication |
| 25658 | Secure server (everything after login) |
| 21058, 21059 | NAT check |
| 31000-31031 | Relay, one port per online player (`relay_port_base`, `relay_slots`) |

Accounts are created on first login: whatever user name and password a player enters becomes their
account. Data lives in `data_dir` as plain text files.

### Playing over the internet

A server at home can serve players at home and outside at once:

```ini
# auto, or your public address
public_ip = auto
# open the ports on the router while the server runs
upnp = true
# only these names can log in
allowed_users = me,friend
```

With `upnp = true` the server asks the router to forward its ports (and UDP 7959, the game's own
port, for the PC it runs on) and removes the forwards when it stops (Ctrl+C or closing its
window); the log lists the mappings. If the server crashed or was killed, run
`acr-dedicated --upnp-clear` (same config) to remove the leftover forwards.
Without UPnP, the log prints the ports to forward by hand. Players outside set the client's Host to
the public address; players at home can keep the server PC's local address. If the router's own
public address is private (CGNAT), outside players cannot reach the server: use a VPN such as
Hamachi or Tailscale and give its address as `public_ip`.

### Game settings file

At login the client downloads a rules file (`gamesettings_c16233.cxb`, about 135 KB) containing
every game mode, XP table, unlock and store price. It is Ubisoft data, so it is **not** included.
Put your own copy at `gamesettings_path`; without it the menus load but matches will not.

### Fewer players and AI experiments

Mode rules (player minimums, scoring, which gameplay "bricks" run) are plain XML inside the
game-settings file, so they can be changed on the server without touching the game.
`tools/gamesettings.py` unpacks, edits and repacks it (pure Python, no dependencies):

```sh
python3 tools/gamesettings.py show gamesettings_c16233.cxb
# let private matches start with one player in every mode
python3 tools/gamesettings.py set-min-players gamesettings_c16233.cxb data/gamesettings_custom.cxb --private 1
# experimental: Training Ground NPC targets inside Deathmatch
python3 tools/gamesettings.py add-npc-targets data/gamesettings_custom.cxb data/gamesettings_custom.cxb --modes deathmatch
```

Point `gamesettings_path` at the new file and give it a new `gamesettings_name`
(for example `gamesettings_c16233_custom.cxb`) so clients don't reuse a cached copy.

### Bot players (experimental)

Bots join a match as their own network player, the same way a second PC does: each one is a
separate Net-Z station run by the server, with its own name (from the bot roster, `data/bots.txt`).
Host a match (for example private Wanted), then type in the server window:

```
bot join            one bot (bot join 3 for three, or bot join FNSlut BenDover)
bots                what each bot is doing
bot leave [name]    remove one bot, or all of them
help                every command
```

Bots can join from the lobby on. In team modes they pick the team with fewer players, against the host when both are
equal, then a character, and spawn when the host does.

In Artifact Assault half of a team goes for the enemy's artifact and brings it home, the other half stays by its own.
Within 25 m of their own artifact bots only go for enemies they can see, because a player's compass is jammed there.
In Deathmatch there is no compass: bots walk about until they see their target and lose it again when it gets out of sight.
They stay inside the part of the map that Deathmatch is played on, which the map file tells (maps are read again once).
In Escort they kill the other team's VIPs or walk with their own; in Corruption a caught bot comes back as the Count.
In Assassinate bots aren't told who is a player: one that runs, climbs, turns about or just stands near them unblended is
found out after a while (`notice` sets how fast). They get closer, lock it, and lose the lock after 5 s out of sight.
In Steal the Artifact they run for it while it lies on the ground and hunt whoever carries it. In Chest Capture the hunted
team's bots each go to a chest of their own and stay by it until it is open; the other team's hunt them there. These modes
need the maps imported, which `bot nav import` does (the server does it by itself when it knows the game's folder).

Each bot writes its traffic to `bot-<name>.peerlog.txt`, readable with `tools/peerlog_decode.py --do`
(`bot log off` turns that off). After spawning, a bot walks back and forth along the path your own player walked, keeping 20 m or more away (`bot pose walk`, the default; `bot pose stand` stands at the farthest spot instead). Without a map it only goes where you have been.

If the server runs on the PC you play on (or is the client's built-in one), it reads the maps for its bots out of your game's files by itself the first time you sign in with the client. By hand, or for a server elsewhere: `bot nav import <game folder>\multi` in the server window reads them straight out of your own game files (`DataPC_*.forge`) and writes one text file per map into `<data_dir>/nav/`. It only has to be done once. Bots then also know the map's haystacks, hay carts and chase breakers from the start (those of stores only after somebody used one). They also swing on its poles, run over its ropes between roofs, and leap from hold to hold up a wall, twice in a row where the holds are far apart. Or dump a single level from the running game: in a match, type `nav dump <file>` in the client console, then put the file in `<data_dir>/nav/` (for example `data/nav/KnightsHospital.txt`), one file per map. The server loads every dump in that folder at start (or the file or folder named by `bot_navmesh` in the ini, or `bot nav <file or folder>` in the server window) and uses the one whose ground is under the host's player, so the right map is picked by itself. On a map with no dump, bots fall back to walking where you walked. With a navmesh, each bot picks its own spot away from you and the other bots, then walks its own routes to its own goals at its own pace (walking only for now; climbing and jumps come later).

Bots carry an ability set, picked anew for every match from what their level has unlocked: Beginner (Disguise) from level 5, Trapper (tripwire bomb, Disguise), Gatekeeper (Closure, firecrackers), Blender (Disguise, Morph), Stalker (Disguise, throwing knives), Chaser (knives, firecrackers), Ghost (Teleport, Disguise), Runner (Closure, smoke bomb), Escape artist (smoke bomb, knives) Disruptor (smoke bomb, firecrackers), Marksman (Hidden Gun, Disguise), Silencer (Mute, knives), Illusionist (Decoy, smoke bomb), Vanguard (Charge, smoke bomb) and Guarded (Bodyguard, firecrackers). From level 6 on they also have a loss streak (Tracker, Reset Cooldowns or Lucky Shot), which comes on after five failures without a kill, and from level 8 on the bonus for three or five kills in a row. Their abilities are crafted from level 30 on, and bots play at most 10 levels above the average of the real players in the match. With `bot attack on` they throw knives at a target that runs away or at their pursuer, a smoke bomb at a pursuer that gets close or at their target right before the kill, and firecrackers from further away. They disguise themselves as another player of the match on the way to a target or when a pursuer is around, use Morph, teleport out of its sight and leave a tripwire bomb for a pursuer who isn't chasing yet, shut the chase breakers around them with Closure in a chase, mute everybody around when a pursuer (now and then a target) gets close, and stop to aim the Hidden Gun at a target 4 to 15 m away, which they can lose out of their aim. How often is the difficulty dial `abilities`. `bot set <name>` gives every bot that joins from then on the same set, `bot set random` goes back. Bots also feel knives, smoke, firecrackers, tripwire bombs and Mute when somebody uses them on a bot, wait at breakers shut by Closure, and can fall for a disguise (less often with a higher `notice` dial).

A bot with a contract walks to its target (it runs while it is far away) and stops next to it. The others use the whole map: `bot near <metres>` (or `bot_near` in the ini) keeps them that close to you, `bot near off` ends it. `bot come [name]` calls one bot or all of them to you, `bot bring [name]` teleports them to free ground within the `bot near` distance of the host (25 m when that is off), as soon as they aren't busy. In the game: TELEPORT BOTS NEAR YOU on the BOTS page, and TELEPORT NEAR YOU for a bot in the list of players.

`tp <player> <x> <y> [height]` puts a player somewhere in the running match, `tp me ...` the one who hosts it; their game has to run our client, which does it within a few seconds. `tp spots` lists the map's corner lanterns, leap of faith beams, ropes, poles and lifts, and `tp me lantern 1` goes to the ground below one of them (`tp me lantern 1 roof` to the roof next to it). `tp tests` lists the spots for the moves that bots still have to see a player make: `tp me next` goes from one to the next and takes the bots along, `tp me again` goes back to it, and `ground` after either starts from the street. The server log says which spot it was.

`bonus xp 2` doubles the XP every match gives, after the game's own calculation; `bonus xp 1.5 min 1000 max 20000` also sets the least and the most a match gives, and `bonus credits ...` does the same for credits (`xp_bonus` and `credits_bonus` in the ini keep it over a restart).

Bots fight unless `bot attack off` (or `bot_attack = off` in the ini) stops them: a bot kills its target once it is within 2 m, and stuns a pursuer it has noticed. How sure a bot is about a pursuer rises while that player runs, climbs, keeps turning about or follows it closely in view, faster in front of the bot than behind it, and falls while the player is blended, walks calmly or is out of sight. Bots repeat the climbs, roof jumps and drops they see players do (`bot climb learned`, or `bot_climb` in the ini, the default); what they learned is kept per map in `<data_dir>/climbs/`, so delete a map's file there to make them forget; for Knights Hospital and Juderia the server comes with some; `bot climb on` lets them climb wherever else the map allows too, without climbing animations there yet, and `bot climb off` keeps them on foot. Bots know the hay of an imported map and learn any other hiding spot when they see a player use it, which is kept per map in `<data_dir>/spots/`. One that sees its target jump in kills it there; one that loses its target close by looks around and sometimes jumps into a known spot, which pushes out whoever is inside. A bot that is being chased runs through a chase breaker when one is near and closes it behind it, and a bot waits at one you closed. `bot difficulty easy|normal|hard` (or `bot_difficulty` in the ini) sets how good and how willing bots are; it is a set of dials from 0 to 100 that can also be set one by one, such as `bot difficulty hide 80`: `breakers`, `climbs` and `hide` (how often a chased bot uses a chase breaker, a climb it knows, or a hiding spot) (`climbs` also: how willing it is to take a climb that gets it to its target clearly sooner; it seldom climbs for no reason), `check` (how often it looks into a hiding spot), `notice` (how fast it notices a pursuer), `abilities` (how often it uses one), `stealth` (how often it takes care not to run or rush in its target's view, so how hard it is to notice and stun) and `reaction` (how fast it hits, and how often it finishes a target on the ground that somebody else killed). Your client tells the server where the chase breakers of the match are; without it, bots only know the ones they saw your player use. `bot options <name>` gives one bot settings of its own, for example `bot options UltAss hard hide 5 attack on set Chaser`; `bot options UltAss reset` takes them back. Bots pick a set of abilities their level allows and that mostly suits the game mode: hiding and poison where everyone plays alone, chasing and disrupting in teams. They cut a running target off instead of following it, get on a roof to come from above, and jump down on a target below. They walk along with groups of civilians, at their pace, and count as blended there, as a player does; a chased bot that is out of sight disappears into one, or into a hiding spot, turns on a single pursuer now and then (sooner beside a teammate), or runs towards its own team. In the modes with something to guard, defenders stay near it among the people and only go for who gives itself away (by running, climbing or hanging about there), and don't follow far; attackers come calmly through the crowd or in one long rush, and wait for a better moment while somebody stands by; a teammate who carries something, or is hunted in view, gets help. In teams, bots help stunned teammates up and get up when a teammate helps them (`reaction`: how often they do). They walk round civilians and each other. A bot that stands still for 5 s says why in the server log ("has stood at"). For tests, `bot focus on` sends every bot that may after the real players at once instead of sharing out the targets: always running, with every ability, and stunning a pursuer on sight. Bots link to every player's game, not only the host's, so all players see them and can be their target.

## Changing a player's level, prestige and credits

In the server window, for any player:

```
profile                                 who is online, with level, prestige, XP and credits
profile <player>                        one player
profile <player> level 50               1 to 50; also ends any prestige
profile <player> prestige 3 credits 5000
profile <player> xp 12345
```

In the game console, for your own account while you are connected to the server: the same without the
name (`profile`, `profile level 50 credits 5000`). The client also adds a "LEVELS AND CREDITS" page to the game's
Data Hub (F2) > Templar Profile for your own account: pick a preset, use left and right, or type a number under "Custom...". `profile_edit` in the ini says who may do that (by
default players on the same PC or network). The game loads the change within a few seconds, with no
restart; during a match it waits until you are back in the menus. The server has a menu there too, also from the pause menu: Data Hub (F2) > Options > SERVER SETTINGS. BOTS in it shows what the server has right now and sets the number of bots, their difficulty and every single dial, whether they attack, how near they stay and their ability set; the other pages are described below. In the list of players (pause menu and lobby) a bot also has BOT OPTIONS, with the same settings for that one bot, TELEPORT NEAR YOU and REMOVE BOT, and a free slot has ADD BOT; `match_edit` in the ini says who may use it (by default only players on your own network). Players without this repository's
`dinput8.dll` get it at their next login.

### Game rules

Data Hub (F2) > Options > SERVER SETTINGS changes the game's rules for everyone on the server:

- MATCH: length, rounds, players, waits and the idle limit for all modes at once.
- GLOBAL: kills and stuns, targeting and chases, the threat meter.
- GAME MODES: for each mode its length and players, targets, spawns, goals and score.
- ABILITIES: cooldowns, durations, ranges and streaks of all abilities; EACH ABILITY, EACH PERK, EACH KILL STREAK and
  EACH LOSS STREAK at the bottom lead to everything about a single one.
- SCORING: every bonus. PROGRESSION: XP and credits, the XP for each level, unlocks and challenges. SHOP: prices.

A page only shows what the game settings file has. Each list marks the game's own value as STANDARD, and most end with
CUSTOM..., where you type a value (a time as 9:30). THIS PAGE BACK TO STANDARD and ALL RULES BACK TO STANDARD undo it.
A rule for one mode or ability counts before the one for all of them.

In the server window, `rules` shows what was changed, `rules poison` the rules with that word in their name,
`rule ability.poison.cooldown 30` changes one, `rule ability.poison.cooldown standard` takes it back and `rule reset` all.
The list is `src/services/rules.txt`. Rules and the BOTS settings are kept in `<data_dir>/server-settings.txt` and
survive a restart.

The server writes the rules into the game settings it sends out; your own copy of the file stays as it is. XP, credits
and what bots do follow at once. This repository's client (`LiveRules` in its ini) puts the other rules into the running
game within a few seconds, also in the middle of a match: a cooldown counts from the next use of the ability, a wait from
the next new target, and a new match length makes the round that is running longer or shorter. A new number of rounds
counts when the next round is due, the numbers of players once the match is over, and levels and unlocks back in the
menus. Without that client a player gets the rules at the next login.

Every bot gets a level, and some a prestige, the first time the server starts with it; the same command changes
it (`profile <bot> level 30`) and the bot carries the new one the next time it joins.

The game derives level and prestige from the total XP, with the level table in the game settings file.

## Connecting the PC version

The game needs two things a stock install no longer has: something to answer its Ubisoft launcher
(Orbit) calls, and a way to reach your server instead of Ubisoft's. This repository includes both,
as open-source Windows programs in `client/`:

- **`dinput8.dll`**, an injector that answers the launcher calls itself (login, multiplayer saves)
  and redirects `onlineconfigservice.ubi.com` to your server;
- **`acr-launcher.exe`**, which installs and updates those files from a server and starts the game.

Players copy `acr-launcher.exe` into the game folder and run it. Servers publish the client files
with `client_files_dir`. See [docs/CLIENT.md](docs/CLIENT.md). The Animus Network injector also
works: see [docs/TESTING_ON_PC.md](docs/TESTING_ON_PC.md).

Use your own `ACRMP.exe` (v1.03). Nothing from the game is distributed here.

## Xbox 360 / emulators

Planned. The 360 build reaches the same backend through Xbox Live's LSP tunnel, so it needs
emulator-side plumbing (DNS/LSP redirection) rather than a hosts file. The server side will check the
version the client reports and only admit the final title update.

## Known gaps

- **Relay** (UDP 31000-31031 by default): every online player gets a relay address as a last-resort
  route for peers that cannot connect directly. Needs real-world testing with strict NATs.
- **Matchmaking filters** are inferred from recorded searches (see `docs/PROTOCOL.md`).
- **PunkBuster**: untested.

## Layout

```
src/prudp     PRUDP v0 transport (checksums, RC4 payloads, fragments, resends)
src/rmc       RMC framing and Quazal serialisation
src/services  authentication, secure server and game services
src/store     file-backed accounts, friends, stats, credits
src/http      online config service
src/nat       NAT check servers
src/app.*     everything wired together (embeddable)
src/dist      client file manifest (shared with the launcher)
client/       Windows injector (dinput8.dll) and launcher, 32-bit
tools/        scripted client and integration test
docs/         protocol notes
```

## Legal

This is an independent, non-commercial interoperability project. It contains no Ubisoft code or
assets. Assassin's Creed is a trademark of Ubisoft Entertainment; this project is not affiliated
with or endorsed by Ubisoft.

## License

MIT, see [LICENSE](LICENSE).
