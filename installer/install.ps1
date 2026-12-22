# Copies the multiplayer mod into Lone Echo. Started by "INSTALL (double-click me).bat".
param([string]$Game, [switch]$FindOnly)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$files = 'dinput8.dll', 'loneecho_photon.dll', 'loneecho_mp.ini'
$sub = 'ready-at-dawn-lone-echo\bin\win7'

function Find-Game {
    $roots = @()
    foreach ($k in Get-ChildItem 'HKCU:\Software\Oculus VR, LLC\Oculus\Libraries' -ErrorAction SilentlyContinue) {
        $roots += (Get-ItemProperty $k.PSPath).OriginalPath
    }
    foreach ($d in Get-PSDrive -PSProvider FileSystem) {
        foreach ($p in 'Program Files\Meta Horizon\Software', 'Program Files\Oculus\Software', 'Meta Horizon\Software', 'Oculus\Software', 'Oculus', 'OculusLibrary', 'Games\Oculus') {
            $roots += $d.Root + $p
        }
    }
    foreach ($r in $roots) {
        if (-not $r) { continue }
        foreach ($t in "$r\Software\$sub", "$r\$sub") {
            if (Test-Path -LiteralPath "$t\loneecho.exe") { return $t }
        }
    }
}

try {
    foreach ($f in $files) {
        if (-not (Test-Path -LiteralPath "$here\$f")) { throw "Unzip the whole folder first (right-click the zip, Extract All), then run this again." }
    }
    if (-not $Game) { $Game = Find-Game }
    while (-not $Game -or -not (Test-Path -LiteralPath "$Game\loneecho.exe")) {
        Write-Host "Could not find Lone Echo by itself."
        $Game = (Read-Host 'Paste the folder that has loneecho.exe in it (or just press Enter to quit)').Trim('" ')
        if (-not $Game) { throw 'Nothing was installed.' }
    }
    Write-Host "Found Lone Echo: $Game"
    if ($FindOnly) { exit 0 }
    if (Get-Process loneecho -ErrorAction SilentlyContinue) { throw 'Lone Echo is running. Close it, then run this again.' }
    foreach ($f in $files) {
        if ($f -like '*.ini' -and (Test-Path -LiteralPath "$Game\$f")) { Write-Host "  kept your settings ($f)"; continue }
        Copy-Item -LiteralPath "$here\$f" -Destination "$Game\$f" -Force
        Write-Host "  installed $f"
    }
    Write-Host "`nDONE! Start Lone Echo, click MULTIPLAYER, then JOIN A GAME, and type your friend's code." -ForegroundColor Green
    exit 0
} catch [System.UnauthorizedAccessException] {
    Write-Host 'Windows did not allow the copy. Right-click the INSTALL file and choose "Run as administrator".' -ForegroundColor Yellow
    exit 1
} catch {
    Write-Host $_.Exception.Message -ForegroundColor Yellow
    exit 1
}
