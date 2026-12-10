@echo off
rem Updates an installed emulator to the newest version. Downloads only the program files that changed
rem (usually just emulator.exe). Games, saves, settings and everything else in the folder are left alone.
rem First time on this PC? Use "Install Emulator.bat" instead.
title Emulator update
set "EMU_SETUP_SELF=%~f0"
powershell -NoProfile -ExecutionPolicy Bypass -Command "$s = [IO.File]::ReadAllText($env:EMU_SETUP_SELF); $i = $s.IndexOf('#POWERSHELL' + '_PART'); Invoke-Expression $s.Substring($i)"
echo.
pause
exit /b

#POWERSHELL_PART
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

# The program files, one by one, plus files.txt (SHA-256, size and path of each). Change this line if the repo moves.
$BaseUrl    = 'https://github.com/Surbrix/Emu/raw/main/app/'
$InstallDir = if ($env:EMU_INSTALL_DIR) { $env:EMU_INSTALL_DIR } else { Join-Path $env:LOCALAPPDATA 'Programs\Emulator' }
$Exe        = Join-Path $InstallDir 'emulator.exe'

# app/ + each part of the path escaped (the parentheses matter: without them a file in a subfolder became "dir name")
function Url($rel) { $BaseUrl + ((($rel -split '/') | ForEach-Object { [Uri]::EscapeDataString($_) }) -join '/') }
# GitHub sometimes drops a big download: try up to 4 times
function Fetch($url, $file) {
  for ($try = 1; ; $try++) {
    try { Invoke-WebRequest -Uri $url -OutFile $file -UseBasicParsing; return }
    catch { if ($try -ge 4) { throw }; Write-Host "    retrying ($($_.Exception.Message))"; Start-Sleep -Seconds (2 * $try) }
  }
}

try {
  Write-Host 'Emulator update' -ForegroundColor Green
  Write-Host "Folder: $InstallDir"
  if (-not (Test-Path $Exe)) { throw "The emulator is not installed in $InstallDir. Run Install Emulator.bat first." }
  $old = (Get-Content (Join-Path $InstallDir 'VERSION.txt') -ErrorAction SilentlyContinue | Select-Object -First 1)

  while (Get-Process -Name emulator -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $Exe }) {
    Write-Host 'The emulator is open. Close it, then press Enter.' -ForegroundColor Yellow
    [void](Read-Host)
  }

  Write-Host 'Checking for changes...'
  $list = (Invoke-WebRequest -Uri ($BaseUrl + 'files.txt') -UseBasicParsing).Content
  if ($list -is [byte[]]) { $list = [Text.Encoding]::UTF8.GetString($list) }
  $entries = foreach ($line in ($list -split "`r?`n")) {
    if ($line -match '^([0-9a-f]{64}) (\d+) (.+)$') {
      $rel = $Matches[3]
      # program files only: never a path that leaves the folder or touches games / saves
      if ($rel -match '\.\.' -or $rel -match '^[/\\]' -or $rel -match ':' -or $rel -match '^roms/' -or $rel -match '(^|/)saves') { continue }
      [pscustomobject]@{ Hash = $Matches[1]; Size = [int64]$Matches[2]; Rel = $rel }
    }
  }
  if (-not $entries) { throw 'The update list could not be read.' }

  $sha = [Security.Cryptography.SHA256]::Create()
  $todo = @(foreach ($e in $entries) {
    $path = Join-Path $InstallDir ($e.Rel -replace '/', '\')
    $same = $false
    if ((Test-Path -LiteralPath $path) -and (Get-Item -LiteralPath $path).Length -eq $e.Size) {
      $fs = [IO.File]::OpenRead($path)
      try { $same = (-join ($sha.ComputeHash($fs) | ForEach-Object { $_.ToString('x2') })) -eq $e.Hash } finally { $fs.Dispose() }
    }
    if (-not $same) { $e }
  })
  if (-not $todo.Count) { Write-Host "Already up to date (version $old)." -ForegroundColor Green; return }

  $mb = [math]::Round((($todo | Measure-Object Size -Sum).Sum) / 1MB, 1)
  Write-Host "Downloading $($todo.Count) changed file(s), $mb MB..."
  $temp = Join-Path $env:TEMP ('emulator-update-' + [guid]::NewGuid().ToString('N'))
  New-Item -ItemType Directory -Path $temp | Out-Null
  try {
    # download and check everything first, then replace: a failed download changes nothing
    $n = 0
    foreach ($e in $todo) {
      $n++
      $file = Join-Path $temp ([string]$n)
      Write-Host "  $($e.Rel)"
      Fetch (Url $e.Rel) $file
      $fs = [IO.File]::OpenRead($file)
      try { $got = -join ($sha.ComputeHash($fs) | ForEach-Object { $_.ToString('x2') }) } finally { $fs.Dispose() }
      if ($got -ne $e.Hash) { throw "$($e.Rel) arrived damaged. Run the update again." }
      $e | Add-Member -NotePropertyName File -NotePropertyValue $file
    }
    foreach ($e in $todo) {
      $path = Join-Path $InstallDir ($e.Rel -replace '/', '\')
      New-Item -ItemType Directory -Force -Path (Split-Path -Parent $path) | Out-Null
      Copy-Item -LiteralPath $e.File -Destination $path -Force
      Unblock-File -LiteralPath $path -ErrorAction SilentlyContinue
    }
  } finally { Remove-Item $temp -Recurse -Force -ErrorAction SilentlyContinue }

  # Since 0.12: Player 2 can join with just the room code, found by a UDP search on port 27888. Older installs only
  # allowed TCP 27888 through the firewall: add the UDP rule once (Windows asks for admin permission).
  $findName = 'Emulator co-op (room code search)'
  $found = Get-NetFirewallApplicationFilter -Program $Exe -ErrorAction SilentlyContinue | Get-NetFirewallRule -ErrorAction SilentlyContinue |
           Where-Object { $_.DisplayName -eq $findName -and $_.Enabled -eq 'True' -and $_.Action -eq 'Allow' }
  if (-not $found -and -not $env:EMU_SETUP_TEST) {
    Write-Host 'Allowing "join with the room code" through Windows Firewall (Windows asks for admin permission once)...'
    $cmd = "Get-NetFirewallRule -DisplayName '$findName' -ErrorAction SilentlyContinue | Remove-NetFirewallRule; " +
           "New-NetFirewallRule -DisplayName '$findName' -Direction Inbound -Program '$Exe' -Action Allow -Profile Any -Protocol UDP -LocalPort 27888 | Out-Null"
    try {
      $p = Start-Process powershell -ArgumentList '-NoProfile', '-Command', $cmd -Verb RunAs -Wait -PassThru -WindowStyle Hidden
      if ($p.ExitCode -ne 0) { Write-Host 'Could not add the firewall rule: Player 2 may need the invite instead of the room code.' -ForegroundColor Yellow }
    } catch { Write-Host 'Skipped (permission was not given): Player 2 may need the invite instead of the room code. Run the update again to retry.' -ForegroundColor Yellow }
  }

  $now = (Get-Content (Join-Path $InstallDir 'VERSION.txt') -ErrorAction SilentlyContinue | Select-Object -First 1)
  Write-Host ''
  Write-Host "Updated $old -> $now. Your games and saves were not touched." -ForegroundColor Green
  if (-not $env:EMU_SETUP_TEST) {
    $answer = Read-Host 'Open the emulator now? (Y/N)'
    if ($answer -match '^[Yy]') { Start-Process $Exe -WorkingDirectory $InstallDir }
  }
}
catch {
  Write-Host ''
  Write-Host "Update failed: $($_.Exception.Message)" -ForegroundColor Red
  Write-Host 'Nothing was changed. If it keeps failing, run Install Emulator.bat instead (games and saves are kept).'
}
