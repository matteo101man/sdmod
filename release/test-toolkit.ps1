param([string]$Game = 'D:\Games\Sleeping Dogs Definitive Edition', [switch]$KeepFixture)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$dist = Join-Path $PSScriptRoot 'dist'
$setup = Join-Path $dist 'SdmodSetup.exe'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$fixtureParent = Split-Path -Parent ([IO.Path]::GetFullPath($Game))
$fixture = Join-Path $fixtureParent ('sdmod-toolkit-test-' + [Guid]::NewGuid().ToString('N'))
$gog = Join-Path $fixture 'Clean GOG'
$steam = Join-Path $fixture 'Steam signature fixture'
New-Item -ItemType Directory -Force $gog, $steam | Out-Null
function Invoke-Verified([string]$Exe, [string[]]$Arguments, [switch]$Fails) {
    $escaped = ($Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $errorLog = Join-Path $fixture 'command-error.txt'
    $proc = Start-Process -FilePath $Exe -ArgumentList $escaped -WindowStyle Hidden -RedirectStandardError $errorLog -Wait -PassThru
    if (($proc.ExitCode -ne 0) -ne $Fails.IsPresent) {
        throw "$([IO.Path]::GetFileName($Exe)) $escaped exited $($proc.ExitCode). $(Get-Content $errorLog -Raw)"
    }
}
function Expect([bool]$Condition, [string]$Failure) { if (!$Condition) { throw $Failure } }
try {
    Get-ChildItem -LiteralPath $Game -File | Where-Object { $_.Extension -in '.big','.bix' -or $_.Name -eq 'sdhdship.exe' } |
        ForEach-Object { New-Item -ItemType HardLink -Path (Join-Path $gog $_.Name) -Target $_.FullName | Out-Null }
    $original = (Get-FileHash (Join-Path $gog 'sdhdship.exe')).Hash
    Invoke-Verified $setup @('--detect', $gog, 'GOG CL492282')
    Invoke-Verified $setup @('--install', $gog)
    $manager = Join-Path $gog 'sdmod\SdmodManager.exe'
    Expect (Test-Path $manager) 'Setup did not deploy the manager.'
    $expectedCatalog = (Get-ChildItem (Join-Path $root 'mods') -Directory | Where-Object { Test-Path (Join-Path $_.FullName 'mod.ini') }).Count
    Expect ((Get-ChildItem (Join-Path $gog 'sdmod\catalog') -Filter '*.jpg').Count -eq $expectedCatalog) 'Missing catalog previews.'
    Expect (Test-Path (Join-Path $gog 'sdmod\docs\GETTING-STARTED.html')) 'Missing guide.'
    Expect (Test-Path (Join-Path $gog 'sdmod\tools\sdpack.exe')) 'Missing authoring tools.'
    $ini = Join-Path $gog 'sdmod\sdmod.ini'
    Set-Content -LiteralPath $ini -Value '[debug]' -Encoding ascii
    Invoke-Verified $manager @('--import', $gog, (Join-Path $dist 'examples\example_taxi.zip'))
    Invoke-Verified $manager @('--disable', $gog, 'example_taxi')
    Expect (Test-Path (Join-Path $gog 'sdmod\mods-disabled\example_taxi\mod.ini')) 'Disable did not preserve the mod.'
    Invoke-Verified $manager @('--enable', $gog, 'example_taxi')
    Expect (Test-Path (Join-Path $gog 'sdmod\mods\example_taxi\mod.ini')) 'Enable did not restore the mod.'
    Invoke-Verified $setup @('--install', $gog)
    Expect (Test-Path $ini) 'Repair removed custom settings.'
    Expect (Test-Path (Join-Path $gog 'sdmod\mods\example_taxi\mod.ini')) 'Repair removed the installed mod.'
    Invoke-Verified $manager @('--remove', $gog, 'example_taxi')
    Expect ((Get-ChildItem (Join-Path $gog 'sdmod\mods-removed') -Directory).Count -eq 1) 'Remove did not archive the mod.'
    Invoke-Verified $manager @('--import', $gog, (Get-ChildItem (Join-Path $gog 'sdmod\mods-removed') -Directory)[0].FullName)

    $project = Join-Path $fixture 'Author Project'
    $resources = Join-Path $project 'src\Data\Mods\fixture_mod'
    New-Item -ItemType Directory -Force $resources | Out-Null
    @('[mod]', 'id=fixture_mod', 'name=Fixture Mod', 'description=Test archive.', 'archive=', 'requires=example_taxi') |
        Set-Content -LiteralPath (Join-Path $project 'mod.ini') -Encoding ascii
    Set-Content -LiteralPath (Join-Path $resources 'example.txt') -Value 'Authoring smoke resource' -Encoding ascii
    $package = Join-Path $fixture 'Fixture authoring.zip'
    Invoke-Verified $manager @('--package', $gog, $project, $package)
    Invoke-Verified $manager @('--import', $gog, $package)
    Expect (Test-Path (Join-Path $gog 'sdmod\mods\fixture_mod\a.bix')) 'The built archive was not installed.'
    Invoke-Verified $manager @('--disable', $gog, 'example_taxi') -Fails
    Invoke-Verified $manager @('--disable', $gog, 'fixture_mod')
    Invoke-Verified $manager @('--disable', $gog, 'example_taxi')
    Invoke-Verified $manager @('--enable', $gog, 'fixture_mod') -Fails
    Invoke-Verified $manager @('--enable', $gog, 'example_taxi')
    Invoke-Verified $manager @('--enable', $gog, 'fixture_mod')

    $bad = Join-Path $fixture 'Malformed package.zip'
    $zip = [IO.Compression.ZipFile]::Open($bad, 'Create')
    try {
        $entry = $zip.CreateEntry('../fixture-escape.txt')
        $writer = [IO.StreamWriter]::new($entry.Open())
        $writer.Write('fixture')
        $writer.Dispose()
    } finally { $zip.Dispose() }
    Invoke-Verified $manager @('--import', $gog, $bad) -Fails
    Expect (!(Test-Path (Join-Path $fixture 'fixture-escape.txt'))) 'A malformed ZIP escaped its fixture.'
    Invoke-Verified $setup @('--uninstall', $gog)
    Expect (!(Test-Path (Join-Path $gog 'dinput8.dll'))) 'Uninstall left the loader installed.'
    Expect (Test-Path (Join-Path $gog 'sdmod\mods\fixture_mod\mod.ini')) 'Uninstall removed the imported mod.'
    Expect ((Get-FileHash (Join-Path $gog 'sdhdship.exe')).Hash -eq $original) 'The stock executable changed.'
    Set-Content -LiteralPath (Join-Path $gog 'dinput8.dll') -Value 'non-toolkit loader fixture' -Encoding ascii
    Invoke-Verified $setup @('--install', $gog) -Fails
    Expect ((Get-Content (Join-Path $gog 'dinput8.dll') -Raw).Trim() -eq 'non-toolkit loader fixture') 'An existing loader was overwritten.'
    Remove-Item -LiteralPath (Join-Path $gog 'dinput8.dll')
    Invoke-Verified $setup @('--install', $gog)

    # A minimal, non-runnable PE-shaped fixture exercises the Steam signature parser only.
    [byte[]]$pe = [byte[]]::new(2048)
    function Put([int]$At, [uint32]$Value, [int]$Size = 4) {
        [Array]::Copy([BitConverter]::GetBytes($Value), 0, $pe, $At, $Size)
    }
    Put 0 0x5A4D 2
    Put 0x3C 0x80
    Put 0x80 0x4550
    Put 0x84 0x8664 2
    Put 0x86 1 2
    Put 0x94 0xF0 2
    Put 0x98 0x20B 2
    Put 0x108 0x201D590
    Put 0x194 0x201D000
    Put 0x198 0x600
    Put 0x19C 0x200
    Put 0x79C 0x201E094
    [IO.File]::WriteAllBytes((Join-Path $steam 'sdhdship.exe'), $pe)
    Invoke-Verified $setup @('--detect', $steam, 'Steam v1.0')
    Invoke-Verified $setup @('--install', $steam)
    Expect (Test-Path (Join-Path $steam 'sdmod\SdmodManager.exe')) 'Steam signature fixture did not install.'
    Write-Output 'PASS: fresh GOG setup, repair, add/disable/enable/remove, dependency checks, archive authoring, ZIP safety, loader ownership, and Steam signature setup.'
    if ($KeepFixture) { Write-Output $gog }
}
finally {
    if (!$KeepFixture -and (Split-Path -Parent $fixture) -eq $fixtureParent -and
        (Split-Path -Leaf $fixture) -like 'sdmod-toolkit-test-*' -and (Test-Path -LiteralPath $fixture)) {
        Remove-Item -LiteralPath $fixture -Recurse -Force
    }
}
