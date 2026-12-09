# Emulator

A desktop emulator for Windows (64-bit) with online co-op.

## Install or update

1. Download **[Install Emulator.bat](https://github.com/Surbrix/Emu/raw/main/Install%20Emulator.bat)** (right-click > Save link as).
2. Double-click it. It downloads the app, installs it to `%LOCALAPPDATA%\Programs\Emulator`, adds the Microsoft Visual C++ runtime if needed, allows co-op through Windows Firewall (Windows asks for admin once), and makes Desktop and Start menu shortcuts.
3. To update later, run **[Update Emulator.bat](https://github.com/Surbrix/Emu/raw/main/Update%20Emulator.bat)** (right-click > Save link as). It downloads only the program files that changed and never touches your games, saves or settings. (Running the installer again also works.)

If Windows SmartScreen warns about the file, click **More info > Run anyway**.

A few free test games made for this emulator are included. Put games you own in `%LOCALAPPDATA%\Programs\Emulator\roms\<console>` or use **Add games** in the app.

## Co-op (up to 4 players on N64 and GameCube)

- Everyone needs the same version (shown in the window title).
- N64: up to 4 players, one per PC. The host sends the game to everyone, so guests don't need a copy. When everyone has joined, the host presses **Start co-op**. If someone joins later, the host presses **Restart with everyone**. If a player leaves, their controller just stays idle.
- GameCube: the same, up to 4 players, one per PC (the disc is sent to everyone and deleted when co-op ends).
- Same house: either PC can host. The internet invite also contains the host's home-network address, so a PC on the same network connects directly.
- Different houses: the host's router must forward TCP port 27888 to the host PC.

## Problems?

Send `%LOCALAPPDATA%\Programs\Emulator\emulator-log.txt` (it lists the PC's hardware, the game speed every few seconds and every co-op step).

Current version: 0.9.5
