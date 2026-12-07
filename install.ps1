# Install or remove the sdmod loader and included mods for Sleeping Dogs: Definitive Edition.
# Additive only: adds <game>\dinput8.dll and <game>\sdmod\. No stock game files change.
# Usage:
#   powershell -ExecutionPolicy Bypass -File install.ps1 [-Game "<dir>"] [-Only tank,mp40] [-Uninstall]
param(
    [string]$Game,
    [switch]$Uninstall,
    [string[]]$Only
)
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot

if (-not $Game) {
    $candidates = New-Object System.Collections.Generic.List[string]
    foreach ($regPath in @(
        "HKLM:\SOFTWARE\GOG.com\Games\1741843789",
        "HKLM:\SOFTWARE\WOW6432Node\GOG.com\Games\1741843789"
    )) {
        if (Test-Path $regPath) {
            $p = (Get-ItemProperty $regPath -ErrorAction SilentlyContinue).path
            if ($p) { $candidates.Add($p) }
        }
    }
    $steamPath = (Get-ItemProperty "HKCU:\Software\Valve\Steam" -ErrorAction SilentlyContinue).SteamPath
    if ($steamPath) {
        $candidates.Add((Join-Path $steamPath "steamapps\common\SleepingDogsDefinitiveEdition"))
    }
    $candidates.Add("C:\Program Files (x86)\Steam\steamapps\common\SleepingDogsDefinitiveEdition")
    $candidates.Add("C:\GOG Games\Sleeping Dogs - Definitive Edition")
    $candidates.Add("D:\Games\Sleeping Dogs Definitive Edition")
    foreach ($c in $candidates) {
        if ($c -and (Test-Path (Join-Path $c "sdhdship.exe"))) {
            $Game = $c
            break
        }
    }
    if (-not $Game) {
        throw "Game folder not found. Pass -Game `"<path to Sleeping Dogs Definitive Edition>`"."
    }
}

if ($Only) { $Only = @($Only | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ }) }
if (-not (Test-Path (Join-Path $Game "sdhdship.exe"))) { throw "sdhdship.exe was not found in $Game" }

$proxy = Join-Path $Game "dinput8.dll"
$marker = Join-Path $Game "sdmod\installed-by-sdmod.txt"

if ($Uninstall) {
    if ((Test-Path $proxy) -and -not (Test-Path $marker)) {
        throw "dinput8.dll exists but was not installed by sdmod. Remove it manually if needed."
    }
    if (Test-Path $proxy) { Remove-Item $proxy -Confirm:$false }
    if (Test-Path (Join-Path $Game "sdmod")) { Remove-Item (Join-Path $Game "sdmod") -Recurse -Confirm:$false }
    Write-Host "sdmod removed from $Game"
    return
}

if ((Test-Path $proxy) -and -not (Test-Path $marker)) {
    throw "Another dinput8.dll is installed. Move it to sdmod\plugins\ before installing sdmod."
}

$dll = Join-Path $root "loader\build\dinput8.dll"
if (-not (Test-Path $dll)) {
    throw "dinput8.dll is not built. Run release\dist\SdmodSetup.exe or build the loader with loader\build.cmd."
}

New-Item -ItemType Directory -Force (Join-Path $Game "sdmod\mods"), (Join-Path $Game "sdmod\plugins") | Out-Null
Copy-Item $dll $proxy -Force
Set-Content -Path $marker -Value "dinput8.dll and this folder were installed by sdmod ($(Get-Date -Format s))" -Encoding utf8

foreach ($m in Get-ChildItem (Join-Path $root "mods") -Directory) {
    if (-not (Test-Path (Join-Path $m.FullName "mod.ini"))) { continue }
    if ($Only -and ($Only -notcontains $m.Name)) { continue }
    $build = Join-Path $m.FullName "build"
    $dst = Join-Path $Game "sdmod\mods\$($m.Name)"
    New-Item -ItemType Directory -Force $dst | Out-Null
    Copy-Item (Join-Path $m.FullName "mod.ini") $dst -Force
    Get-ChildItem -LiteralPath $m.FullName -File | Where-Object {
        $_.Name -in "thumbnail.jpg", "thumbnail.png" -or
        $_.Extension -in '.xml', '.txt', '.bix', '.big', '.bnk', '.sdgp', '.sdanim', '.sdui', '.ttf'
    } | Copy-Item -Destination $dst -Force
    if (Test-Path $build) {
        Get-ChildItem -LiteralPath $build -File | Where-Object {
            $_.Extension -in '.bix', '.big', '.bnk', '.sdgp', '.sdanim', '.sdui', '.ttf'
        } | Copy-Item -Destination $dst -Force
    }
    Write-Host "Installed mod $($m.Name) -> $dst"
}
Write-Host "sdmod installed to $Game. Log file: $Game\sdmod\sdmod.log"
