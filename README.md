# Emulator

A desktop emulator for Windows (64-bit) with online co-op.

## Install or update

1. Download **[Install Emulator.bat](https://github.com/Surbrix/Emu/raw/main/Install%20Emulator.bat)** (right-click > Save link as).
2. Double-click it. It downloads the app, installs it to `%LOCALAPPDATA%\Programs\Emulator`, adds the Microsoft Visual C++ runtime if needed, allows co-op through Windows Firewall (Windows asks for admin once), and makes Desktop and Start menu shortcuts.
3. Run it again any time to update. Your games and saves are kept.

If Windows SmartScreen warns about the file, click **More info > Run anyway**.

No games are included. Put games you own in `%LOCALAPPDATA%\Programs\Emulator\roms\<console>` or use **Add games** in the app.

## Co-op

- Both players need the same version (shown in the window title).
- Same house: either PC can host. The internet invite also contains the host's home-network address, so a PC on the same network connects directly.
- Different houses: the host's router must forward TCP port 27888 to the host PC.

## Problems?

Send `%LOCALAPPDATA%\Programs\Emulator\emulator-log.txt` (it lists the PC's hardware, the game speed every few seconds and every co-op step).

Current version: 0.9.3
