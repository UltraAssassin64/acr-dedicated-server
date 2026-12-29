# Bot players

Bots are being added in steps. This first step is the server side: the bot roster and bot profiles.
The in-game part, where bots join matches and play, comes next.

## The roster file

The server reads `bots.txt` from its data folder (`data/bots.txt`, or `acr-offline\bots.txt` in
offline mode), or the path in `bots_file =`. If the file is missing, the server writes a default one
with these bots: FNSlut, UltAss, DixieNormous, BenDover, EzioAuditore, MajorNelson and BendGen.
Edit it and share it freely. Changes apply the next time the server starts.

```
# Name [look=AccountName|random] [skill=easy|normal|hard]
looks: EzioLook AltairLook
EzioAuditore look=EzioLook skill=hard
MajorNelson look=random
BenDover
```

- Each name becomes a bot account. The game can look it up like any player: name, picture, emblem
  and stats.
- Nobody can log in with a bot's name. If a player account already uses the name, that bot is
  skipped.
- **Profiles (`look=`).** A bot can show another account's picture and emblem. To make one, log in
  once with a new name such as `EzioLook`, choose a picture and emblem in the game, and point bots at
  it. Every bot that uses that look updates when you change it.
- **`look=random`** picks one of the `looks:` accounts each time the server starts, so the same bot
  can look different from one session to the next.
- **No look.** Bots without a look use a default picture and emblem.
- **`skill=`** sets the level. The default, `adaptive`, learns from each player's results. `easy`, `normal`
  and `hard` fix the bot at 25, 50 or 75 on the 0 to 100 scale. `min=` and `max=` bound an adaptive bot
  (default 30 to 90).

## Adaptive ratings

The server keeps each adaptive bot's rating separately for every player, in `bots-state.txt` next to
`bots.txt` (one line per bot and player: `EzioAuditore UltraAssaSSin64 62 WWLDW`). After a match,
the game's host reports every bot's and player's score.

- **Scoring a result:** a player more than 10% ahead of a bot (at least 100 points) is a win for the
  player, the reverse is a loss, and anything closer is a draw.
- **Moving the rating:** the rating moves by 6 times the average of the last 10 results, rounded. Ten
  straight wins move it 6 points per match; mixed results barely move it.
- **Shared matches:** when several people play together, a bot plays at the average of their ratings.
- **Lobby override:** the lobby can still set one level for all bots before a match. Difficulty never
  changes during a match.

`bots_fill_to = N` in `acr-server.ini` fills public and private matches with bots up to N players
(0, the default, turns it off). Offline mode fills to the mode's player count.

### Bots in matchmaking

`matchmaking_bots = on` (server window: `bot matchmaking on`, in the game: SERVER SETTINGS > MATCHMAKING) lets bots fill public matches; offline mode
has it on. A player who finds nobody waits in a match of their own, which the game closes after about 20
seconds before it searches again. After `wait` seconds in all, and `failed` such matches, bots come in one by one.

- `free=0` fills the match, `free=2` always leaves two places.
- A search counts only real players and offers the match with most of them first. If bots fill it, one leaves at once:
  from the team with the fewest real players.
- With `come_go=on` a bot leaves every few minutes and another one takes its place. A bot that is stuck again and again
  leaves too.
- A player who left a match twice isn't offered it again until it goes on to its next match.
- Every match needs a real player as host. For now bots play in one match at a time.

## Community protocol (250)

Our client code calls these; the stock game never does.

| Call | Purpose |
|------|---------|
| `250.1 Hello(u32 api)` | Returns api version, feature bits (1 = bots), server name. An answer means Enhanced mode. |
| `250.2 GetBots(list<string> players)` | Returns `fill_to` and every bot: pid, name, look account, rating for these players, skill. |
| `250.3 ReportMatch(bots, players)` | Each a list of {name, score}. Returns the new rating per bot and player. |

## What the game stores

The player's look is stats board 9 (the game calls it TemplarProfile), read with `108.3`:

| Stat | Meaning |
|------|---------|
| 1 | picture: TemplarCardTextureID of an UnlockableTemplarCard (64 in the game) |
| 2 | emblem pattern texture (CharacterEmblemTexture) |
| 3 | emblem pattern colour (ARGB) |
| 4 | emblem symbol texture (CharacterEmblemTexture) |
| 5 | emblem symbol colour (ARGB) |

The ids are hashes of game assets. The safe way to get a valid one is to choose it in the game.
