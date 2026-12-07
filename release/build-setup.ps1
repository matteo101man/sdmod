param([string]$Out = (Join-Path $PSScriptRoot 'dist'))
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$Out = [IO.Path]::GetFullPath($Out)
$loader = Join-Path $root 'loader\build\dinput8.dll'
$packer = Join-Path $root 'target\release\sdpack.exe'
$csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
foreach ($file in $loader, $packer, $csc) {
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "Required build input is missing: $file" }
}
$work = Join-Path ([IO.Path]::GetTempPath()) ('sdmod-setup-build-' + [Guid]::NewGuid().ToString('N'))
$payload = Join-Path $work 'payload'
$mod = Join-Path $payload 'sdmod'
$examples = Join-Path $mod 'docs\examples'
New-Item -ItemType Directory -Force $Out, $payload, $examples, (Join-Path $mod 'catalog'), (Join-Path $mod 'tools'), (Join-Path $mod 'docs\specs') | Out-Null
$code = @(Get-ChildItem (Join-Path $root 'manager') -Filter '*.cs' | ForEach-Object FullName)
$references = @('System.Windows.Forms.dll','System.Drawing.dll','System.IO.Compression.dll','System.IO.Compression.FileSystem.dll','Microsoft.CSharp.dll') |
    ForEach-Object { "/reference:$_" }
try {
    Copy-Item -LiteralPath $loader -Destination (Join-Path $payload 'dinput8.dll')
    Copy-Item -LiteralPath $packer -Destination (Join-Path $mod 'tools\sdpack.exe')
    Copy-Item -LiteralPath (Join-Path $root 'docs\GETTING-STARTED.html') -Destination (Join-Path $mod 'docs')
    (Get-Content -LiteralPath (Join-Path $root 'README.md') -Raw).Replace('docs/GETTING-STARTED.html', 'GETTING-STARTED.html') |
        Set-Content -LiteralPath (Join-Path $mod 'docs\REFERENCE.md') -Encoding utf8
    Get-ChildItem -LiteralPath (Join-Path $root 'specs') -Filter '*.md' -File | Copy-Item -Destination (Join-Path $mod 'docs\specs')
    $example = Join-Path $root 'docs\examples\example_taxi'
    Compress-Archive -LiteralPath (Join-Path $example 'mod.ini'), (Join-Path $example 'thumbnail.jpg') -DestinationPath (Join-Path $examples 'example_taxi.zip')
    foreach ($item in Get-ChildItem (Join-Path $root 'mods') -Directory | Sort-Object Name) {
        if (!(Test-Path -LiteralPath (Join-Path $item.FullName 'mod.ini'))) { continue }
        $image = Join-Path $item.FullName 'thumbnail.jpg'
        if (!(Test-Path -LiteralPath $image)) { throw "Missing catalog thumbnail for $($item.Name)" }
        Copy-Item -LiteralPath $image -Destination (Join-Path $mod "catalog\$($item.Name).jpg")
    }
    & $csc /nologo /optimize+ /platform:x64 /target:winexe "/out:$mod\SdmodManager.exe" @references @code
    if ($LASTEXITCODE -ne 0) { throw 'The desktop manager did not compile.' }
    $zip = Join-Path $work 'setup.zip'
    Compress-Archive -Path (Join-Path $payload '*') -DestinationPath $zip
    $setup = Join-Path $work 'SdmodSetup.exe'
    & $csc /nologo /optimize+ /platform:x64 /target:winexe "/resource:$zip,setup.zip" "/out:$setup" @references @code
    if ($LASTEXITCODE -ne 0) { throw 'The setup executable did not compile.' }
    Copy-Item -LiteralPath $setup -Destination (Join-Path $Out 'SdmodSetup.exe') -Force
    Copy-Item -LiteralPath (Join-Path $mod 'docs\GETTING-STARTED.html') -Destination $Out -Force
    $outExamples = Join-Path $Out 'examples'
    New-Item -ItemType Directory -Force $outExamples, (Join-Path $Out 'specs') | Out-Null
    Copy-Item -LiteralPath (Join-Path $examples 'example_taxi.zip') -Destination $outExamples -Force
    Copy-Item -LiteralPath (Join-Path $mod 'docs\REFERENCE.md') -Destination $Out -Force
    Get-ChildItem (Join-Path $mod 'docs\specs') -File | Copy-Item -Destination (Join-Path $Out 'specs') -Force
    $hash = (Get-FileHash -LiteralPath (Join-Path $Out 'SdmodSetup.exe')).Hash.ToLowerInvariant()
    Set-Content -LiteralPath (Join-Path $Out 'SHA256SUMS.txt') -Value "$hash  SdmodSetup.exe" -Encoding ascii
    Write-Output (Join-Path $Out 'SdmodSetup.exe')
}
finally {
    if ((Split-Path -Parent $work).TrimEnd('\') -eq ([IO.Path]::GetTempPath()).TrimEnd('\') -and
        (Split-Path -Leaf $work) -like 'sdmod-setup-build-*' -and (Test-Path -LiteralPath $work)) {
        Remove-Item -LiteralPath $work -Recurse -Force
    }
}
