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
- **`skill=`** is stored for the in-game bot code. The default is `normal`.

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
