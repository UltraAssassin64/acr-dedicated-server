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

1. Open the Animus Network launcher and find the **Server** field.
2. Press **+**, add `127.0.0.1` (or the server PC's LAN address), then select it in the
   **Select Server** list. The launcher writes it into `AnimusInjector.ini` as `RedirectHost`
   for you, so you don't need to edit the ini.
3. Start the game from the launcher as usual.

**Or, without Animus** (once `ACRMP.exe` is in the folder): copy `acr-launcher.exe` and
`dinput8.dll` from the `acr-client-Windows` build into the game folder, run
`acr-launcher setup 127.0.0.1` there, then `acr-launcher play`. Animus's `dinput8.dll` is kept as
`dinput8.dll.acr-backup` and `acr-launcher uninstall` puts it back. Send `acr-client.log` instead of
`AnimusInjector.log`. See `docs/CLIENT.md`.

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

In the launcher, select `animusnetwork.com` in the **Select Server** list again.
