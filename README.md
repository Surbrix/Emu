# Emulator

A desktop emulator for Windows (64-bit) with online co-op.

## Install or update

1. Download **[Install Emulator.bat](https://github.com/Surbrix/Emu/raw/main/Install%20Emulator.bat)** (right-click > Save link as).
2. Double-click it. It downloads the app, installs it to `%LOCALAPPDATA%\Programs\Emulator`, adds the Microsoft Visual C++ runtime if needed, allows co-op through Windows Firewall (Windows asks for admin once), and makes Desktop and Start menu shortcuts.
3. To update later, use the **Update Emulator** shortcut (Desktop or Start menu), or run any copy of **[Update Emulator.bat](https://github.com/Surbrix/Emu/raw/main/Update%20Emulator.bat)** you already have. It first fetches its own newest version from GitHub, then downloads only the program files that changed, so you never need to download the zip or the updater again. Your games, saves and settings are never touched. (Running the installer again also works.)

If Windows SmartScreen warns about the file, click **More info > Run anyway**.

**Installer window opens and closes right away?** Windows blocked the downloaded file, or the web page was saved instead of the file (open it with right-click > Edit: the real one starts with `@echo off`). Install this way instead: open **PowerShell** from the Start menu, paste this line and press Enter:

```powershell
$f="$env:TEMP\Install Emulator.bat"; iwr 'https://github.com/Surbrix/Emu/raw/main/Install%20Emulator.bat' -OutFile $f -UseBasicParsing; & $f
```

It downloads the same installer straight from GitHub and runs it, and the window stays open so any error can be read.

A few free test games made for this emulator are included. Put games you own in `%LOCALAPPDATA%\Programs\Emulator\roms\<console>` or use **Add games** in the app.

## PlayStation 3

- Built in (RPCS3's emulation, inside the app). Install the PS3 firmware once: get **PS3UPDAT.PUP** from Sony's PlayStation website, then use **Install PKG / Firmware** on the PlayStation 3 page. Firmware and games are never included here.
- Put games you own in `roms\ps3` (disc folders or .iso) or install .pkg files the same way.
- **Boot PlayStation 3** (top of the PlayStation 3 page) opens the PS3 System Menu (XMB) with no game; your disc games show in its Game column. The first boot compiles the firmware once, which takes a few minutes.
- **Settings** (next to Host Co-op) changes resolution, speed and controls while the game runs.

## Co-op (up to 4 players on N64 and GameCube, 2 on PS3)

- Everyone needs the same version (shown in the window title).
- **Join with the room code**: the host gets a 6-character code (like `K7M2QX`). On the same network Player 2 types just the code. From another house, the host copies the **internet invite** (found automatically) and Player 2 pastes it in the same box. Every room is encrypted.
- PS3: the game runs on the host's PC and is streamed to Player 2 (1920x1080, 60 fps). Player 2 sees the same Settings panel as the host; changes from either side apply to the game on both screens. Use it with games that have split-screen multiplayer.
- N64: up to 4 players, one per PC. The host sends the game to everyone, so guests don't need a copy. When everyone has joined, the host presses **Start co-op**. If someone joins later, the host presses **Restart with everyone**. If a player leaves, their controller just stays idle.
- GameCube: the same, up to 4 players, one per PC (the disc is sent to everyone and deleted when co-op ends).
- Same house: either PC can host. The internet invite also contains the host's home-network address, so a PC on the same network connects directly.
- Different houses: use the **internet invite**, not the room code (the room code only searches the host's own network). The app asks the host's router to open TCP port 27888 by itself (UPnP); the host window says whether it worked. If the router doesn't allow that, forward TCP 27888 to the host PC in the router's settings.
- After updating from an older version, the updater asks once for admin permission to let the room-code search (UDP 27888) through Windows Firewall.

## Problems?

Send `%LOCALAPPDATA%\Programs\Emulator\emulator-log.txt` (it lists the PC's hardware, the game speed every few seconds and every co-op step).

The PS3 core is RPCS3 (GPL-2.0, https://rpcs3.net) built as a library; its license and source (RPCS3 commit + our changes) are in `app/licenses` and `app/source/ps3core`.

Current version: 0.12.26
