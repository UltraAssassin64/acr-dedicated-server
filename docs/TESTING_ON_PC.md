# Testing acr-dedicated on a Windows PC

This runs the server and the game on the same PC (or two PCs on one network). It assumes the game
is installed through the Animus Network launcher, whose injector sends the game to a server address
configured in `AnimusInjector.ini`. We point that address at our server instead.

## 1. Get the server

1. Download **acr-dedicated-Windows** from the latest successful run under the repository's
   **Actions** tab (artifacts are at the bottom of the run page) and unzip it, e.g. to `C:\acr-server`.
2. Put your game-settings file in `C:\acr-server\data\` (see README, "Game settings file").
3. Create `C:\acr-server\acr-server.ini`:

   ```ini
   public_ip = 127.0.0.1
   gamesettings_path = data/gamesettings_custom.cxb
   gamesettings_name = gamesettings_c16233_custom.cxb
   log_file = acr-server.log
   verbose = true
   ```

   Use a new `gamesettings_name` every time you change the file, so the game doesn't reuse a
   cached copy. For two PCs, set `public_ip` to the LAN address of the PC running the server.

4. Start it from a command prompt in that folder: `acr-dedicated.exe -c acr-server.ini`.
   Allow it through the Windows firewall when asked. It needs TCP port 80: if another program
   already uses it, the log says `cannot listen on TCP 0.0.0.0:80`; stop that program or run the
   prompt as administrator.

## 2. Point the game at it

1. In the game folder, copy `AnimusInjector.ini` to `AnimusInjector.ini.bak`.
2. Edit `AnimusInjector.ini` and change the `[Network]` line to `RedirectHost=127.0.0.1`
   (or the server PC's LAN address).
3. Make the file read-only (`attrib +r AnimusInjector.ini`) so the launcher can't change it back.
4. Start the game the usual way. If the launcher refuses because the file is read-only, start
   `ACRMP.exe` directly from the game folder instead.

The first login creates an account on your server with the user name and password the launcher
passes to the game. The server log should show `auth: '<name>' logged in as pid 9500`.

## 3. What to test

- The main menu loads, with the welcome news from `acr-server.ini`.
- **Custom/private match** in Deathmatch alone. With a "min 1" settings file it should start
  instead of waiting for players.
- With the NPC test file: whether Training-style NPC targets appear, and whether anything hunts you.
- End the match and check that XP and credits stick after restarting the game.

Send back `acr-server.log` and `AnimusInjector.log`, plus notes on what you saw.

## 4. Going back to Animus

Remove read-only (`attrib -r AnimusInjector.ini`) and restore `AnimusInjector.ini.bak`.
