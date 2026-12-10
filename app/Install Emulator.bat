@echo off
rem Installs or updates the emulator on this PC. This one file is all another PC needs.
rem   - downloads Emulator.zip from GitHub (or uses an Emulator.zip sitting next to this file)
rem   - installs to %LOCALAPPDATA%\Programs\Emulator (no admin needed; your games and saves are kept on update)
rem   - adds the Microsoft Visual C++ runtime if missing (GameCube / Dolphin needs it)
rem   - lets the emulator through Windows Firewall so this PC can host co-op (asks for admin once)
rem   - makes Desktop and Start menu shortcuts
title Emulator setup
set "EMU_SETUP_SELF=%~f0"
powershell -NoProfile -ExecutionPolicy Bypass -Command "$s = [IO.File]::ReadAllText($env:EMU_SETUP_SELF); $i = $s.IndexOf('#POWERSHELL' + '_PART'); Invoke-Expression $s.Substring($i)"
echo.
pause
exit /b

#POWERSHELL_PART
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'   # Windows PowerShell downloads ~10x slower with the progress bar on
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

# Where the app comes from. Change this one line if the release moves to another GitHub repository.
$DownloadUrl = 'https://github.com/Surbrix/Emu/raw/main/Emulator.zip'
$InstallDir  = if ($env:EMU_INSTALL_DIR) { $env:EMU_INSTALL_DIR } else { Join-Path $env:LOCALAPPDATA 'Programs\Emulator' }
$TestRun     = [bool]$env:EMU_SETUP_TEST   # tests only: skip the runtime, firewall and shortcut steps
$Exe         = Join-Path $InstallDir 'emulator.exe'

function Step($text) { Write-Host ''; Write-Host "== $text" -ForegroundColor Cyan }

try {
  Write-Host 'Emulator setup' -ForegroundColor Green
  Write-Host "Install folder: $InstallDir"

  if (-not [Environment]::Is64BitOperatingSystem) { throw 'This emulator needs 64-bit Windows.' }

  while (Get-Process -Name emulator -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $Exe }) {
    Write-Host 'The emulator is open. Close it, then press Enter.' -ForegroundColor Yellow
    [void](Read-Host)
  }

  # 1. Get Emulator.zip
  $temp = Join-Path $env:TEMP ('emulator-setup-' + [guid]::NewGuid().ToString('N'))
  New-Item -ItemType Directory -Path $temp | Out-Null
  $zip = Join-Path $temp 'Emulator.zip'
  $localZip = Join-Path (Split-Path -Parent $env:EMU_SETUP_SELF) 'Emulator.zip'
  if (Test-Path $localZip) {
    Step 'Using Emulator.zip from this folder'
    Copy-Item $localZip $zip
  } else {
    Step 'Downloading the emulator (about 50 MB)'
    try { Invoke-WebRequest -Uri $DownloadUrl -OutFile $zip -UseBasicParsing }
    catch { throw "Download failed: $($_.Exception.Message)`nCheck the internet connection, or put Emulator.zip next to this file and run it again." }
  }

  # 2. Unpack and copy over the old version (only files in the zip are replaced: games, saves and settings stay)
  Step 'Installing'
  $unpacked = Join-Path $temp 'files'
  Expand-Archive -Path $zip -DestinationPath $unpacked -Force
  if (-not (Test-Path (Join-Path $unpacked 'emulator.exe'))) { throw 'The download is not a valid Emulator.zip (emulator.exe missing).' }
  New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
  Copy-Item (Join-Path $unpacked '*') $InstallDir -Recurse -Force
  Get-ChildItem $InstallDir -Recurse -File | Unblock-File
  Remove-Item $temp -Recurse -Force -ErrorAction SilentlyContinue
  $version = Get-Content (Join-Path $InstallDir 'VERSION.txt') -ErrorAction SilentlyContinue
  Write-Host "Installed version $version"

  if ($TestRun) { Write-Host 'Test run: stopping before the system steps.'; return }

  # 3. Microsoft Visual C++ runtime (Dolphin, for GameCube games, needs it)
  Step 'Checking the Microsoft Visual C++ runtime'
  $vc = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64' -ErrorAction SilentlyContinue
  if (-not $vc -or $vc.Installed -ne 1 -or $vc.Major -lt 14 -or ($vc.Major -eq 14 -and $vc.Minor -lt 40)) {
    Write-Host 'Not found (or too old). Installing it from Microsoft (Windows will ask for permission)...'
    $redist = Join-Path $env:TEMP 'vc_redist.x64.exe'
    Invoke-WebRequest -Uri 'https://aka.ms/vs/17/release/vc_redist.x64.exe' -OutFile $redist -UseBasicParsing
    $p = Start-Process $redist -ArgumentList '/install', '/passive', '/norestart' -Verb RunAs -Wait -PassThru
    if ($p.ExitCode -notin 0, 1638, 3010) { Write-Host "The runtime installer ended with code $($p.ExitCode). GameCube games may not start." -ForegroundColor Yellow }
    Remove-Item $redist -ErrorAction SilentlyContinue
  } else { Write-Host 'OK' }

  # 4. Windows Firewall: allow incoming co-op connections to the emulator (TCP 27888), on home and public networks
  Step 'Allowing co-op through Windows Firewall'
  # TCP 27888 = the game connection, UDP 27888 = Player 2 finding the host by room code on the same network
  $ruleName = 'Emulator co-op'
  $findName = 'Emulator co-op (room code search)'
  $rules = Get-NetFirewallApplicationFilter -Program $Exe -ErrorAction SilentlyContinue | Get-NetFirewallRule -ErrorAction SilentlyContinue |
           Where-Object { $_.Enabled -eq 'True' -and $_.Action -eq 'Allow' }
  if (($rules | Where-Object DisplayName -eq $ruleName) -and ($rules | Where-Object DisplayName -eq $findName)) { Write-Host 'Already allowed' }
  else {
    Write-Host 'Windows will ask for admin permission once (needed to change the firewall).'
    $cmd = "Get-NetFirewallRule -DisplayName '$ruleName','$findName' -ErrorAction SilentlyContinue | Remove-NetFirewallRule; " +
           "New-NetFirewallRule -DisplayName '$ruleName' -Direction Inbound -Program '$Exe' -Action Allow -Profile Any -Protocol TCP -LocalPort 27888 | Out-Null; " +
           "New-NetFirewallRule -DisplayName '$findName' -Direction Inbound -Program '$Exe' -Action Allow -Profile Any -Protocol UDP -LocalPort 27888 | Out-Null"
    try {
      $p = Start-Process powershell -ArgumentList '-NoProfile', '-Command', $cmd -Verb RunAs -Wait -PassThru -WindowStyle Hidden
      if ($p.ExitCode -eq 0) { Write-Host 'Done' } else { Write-Host 'Could not add the firewall rule. Hosting co-op may not work on this PC.' -ForegroundColor Yellow }
    } catch { Write-Host 'Skipped (permission was not given). Hosting co-op may not work on this PC; run this file again to retry.' -ForegroundColor Yellow }
  }

  # 5. Shortcuts
  Step 'Making shortcuts'
  $shell = New-Object -ComObject WScript.Shell
  foreach ($folder in [Environment]::GetFolderPath('Desktop'), [Environment]::GetFolderPath('Programs')) {
    $link = $shell.CreateShortcut((Join-Path $folder 'Emulator.lnk'))
    $link.TargetPath = $Exe
    $link.WorkingDirectory = $InstallDir
    $link.Description = 'Emulator'
    $link.Save()
    # "Update Emulator": the updater in the emulator's folder (it fetches its own newest version from GitHub first)
    $update = Join-Path $InstallDir 'Update Emulator.bat'
    if (Test-Path -LiteralPath $update) {
      $link = $shell.CreateShortcut((Join-Path $folder 'Update Emulator.lnk'))
      $link.TargetPath = $update
      $link.WorkingDirectory = $InstallDir
      $link.IconLocation = "$Exe,0"
      $link.Description = 'Update the emulator from GitHub'
      $link.Save()
    }
  }
  Write-Host 'Desktop and Start menu shortcuts made (Emulator, Update Emulator)'

  Write-Host ''
  Write-Host 'All done.' -ForegroundColor Green
  Write-Host "Put your games in $InstallDir\roms (or use Add games in the app)."
  Write-Host "If something goes wrong, send the file $InstallDir\emulator-log.txt"
  $answer = Read-Host 'Open the emulator now? (Y/N)'
  if ($answer -match '^[Yy]') { Start-Process $Exe -WorkingDirectory $InstallDir }
}
catch {
  Write-Host ''
  Write-Host "Setup failed: $($_.Exception.Message)" -ForegroundColor Red
}
