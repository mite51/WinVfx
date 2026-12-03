param(
    [string]$BuildDir = "$PSScriptRoot\..\build\Release",
    [string]$OutDir   = "$PSScriptRoot\..\dist"
)

$ErrorActionPreference = "Stop"

$stageName = "WinVfx-Portable"
$stageDir  = Join-Path $OutDir $stageName
$zipPath   = Join-Path $OutDir "$stageName.zip"

if (Test-Path $stageDir) { Remove-Item -Recurse -Force $stageDir }
if (Test-Path $zipPath)  { Remove-Item -Force $zipPath }

New-Item -ItemType Directory -Force -Path (Join-Path $stageDir "shaders") | Out-Null

Copy-Item -Force (Join-Path $BuildDir "WinVfx.exe")       $stageDir
Copy-Item -Force (Join-Path $BuildDir "WinVfxHook64.dll") $stageDir
Copy-Item -Force (Join-Path $BuildDir "shaders\*.hlsl")   (Join-Path $stageDir "shaders")

# Create empty marker so settings.ini stays self-contained inside the portable folder
Set-Content -Path (Join-Path $stageDir "portable.txt") -Value "Keep settings.ini inside this folder (delete this file to store settings in %APPDATA%\WinVfx instead)." -Encoding UTF8

$readme = @"
WinVfx — Portable Windows 11 GPU Window Transition Engine
==========================================================

Quick Start
-----------
1. Extract this entire folder anywhere (keep WinVfx.exe, WinVfxHook64.dll,
   and the shaders\ folder together).
2. Double-click WinVfx.exe.
   - If Windows SmartScreen appears (unsigned preview build), click
     "More info" -> "Run anyway".
   - Look for the glowing cyan-violet prism icon in the Windows system tray
     (bottom-right, or inside the ^ overflow arrow).
3. Left-click the tray icon to open Settings:
   - Check one effect on the left, or check MULTIPLE effects to randomly
     cycle through them on every window open/close/minimize/restore!
   - Adjust the Transition Speed slider (even up to 4.0s slow-motion) and
     fine-tune each effect live:
       * Mac / Genie
       * Tile Effect (Square Grid, Hexagons, Circles, Diamonds, Tetris)
       * Blinds (Horizontal / Vertical / Diagonal, Middle Cut, Shake, Glow)
       * Cloth Simulation (3D Verlet physics: Pinch, Curtain, Flag Scroll, Tablecloth)
       * Portal / Wormhole
       * Fire / Ember Burn
       * Elastic Morph (Maximize / Unmaximize)
4. Right-click the tray icon to Pause/Resume, Reload Shaders, Restore All
   Windows, or Exit WinVfx cleanly.

Safety & Recovery
-----------------
- WinVfx never injects into dwm.exe and automatically restores every window
  on pause, exit, or crash.
- Panic-restore hotkey at any time:  Ctrl + Alt + Shift + R
- Command-line emergency rescue:     WinVfx.exe --restore-all
- Optional diagnostic console:       WinVfx.exe --console

Settings Storage
----------------
- Because portable.txt is present in this folder, your settings are saved
  right here in settings.ini (delete the folder to completely uninstall).
- Delete portable.txt if you prefer storing settings in %APPDATA%\WinVfx\.

Requirements
------------
- Windows 11 (64-bit) with a Direct3D 11 GPU.
- No installer, no admin rights, and no Visual C++ Redistributable required.
"@

Set-Content -Path (Join-Path $stageDir "README.txt") -Value $readme -Encoding UTF8

Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory(
    $stageDir,
    $zipPath,
    [System.IO.Compression.CompressionLevel]::Optimal,
    $true
)

$zipSizeKB = [math]::Round((Get-Item $zipPath).Length / 1KB, 1)
Write-Host "[OK] Created portable package: $zipPath ($zipSizeKB KB)"
