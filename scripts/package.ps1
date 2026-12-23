<#
.SYNOPSIS
ビルド結果を配布用の zip にまとめます。
.DESCRIPTION
EXE と DLL (speech.cpp の speech\ を含む)、VC++ ランタイム、setup.ps1、README、ライセンスを
WhisperCaption-WASAPI-<Version>-<Variant>\ に集めて zip にします。VC++ ランタイムは
開発者コマンドプロンプトの VCToolsRedistDir から取ります。リリースの Workflow が使います。
.EXAMPLE
powershell -ExecutionPolicy Bypass -File .\scripts\package.ps1 -Build .\build-vulkan -Variant vulkan -Version v1.0.0 -SpeechLicense C:\speech\LICENSE
#>
[CmdletBinding()]
param(
    # EXE と DLL のあるビルドのフォルダー
    [Parameter(Mandatory)] [string]$Build,
    # cpu、cuda、vulkan: 含まれるべき ggml のバックエンドを確かめる
    [Parameter(Mandatory)] [ValidateSet('cpu', 'cuda', 'vulkan')] [string]$Variant,
    [Parameter(Mandatory)] [ValidatePattern('^[0-9A-Za-z._-]+$')] [string]$Version,
    # speech.cpp の LICENSE (リリースの zip には含まれない)
    [Parameter(Mandatory)] [string]$SpeechLicense,
    [string]$Output = 'dist',
    # VC++ ランタイムの再頒布可能ファイルのフォルダー。既定は開発者コマンドプロンプトの VCToolsRedistDir
    [string]$Redist = $env:VCToolsRedistDir
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$source = (Resolve-Path -LiteralPath $Build).ProviderPath

function Test-File([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "ありません: $Path" }
}

# What a working package needs. speech.cpp has its own ggml with its own CPU
# and Vulkan backends, whatever the variant.
foreach ($file in 'WhisperCaption-WASAPI.exe', 'whisper.dll', 'ggml.dll', 'ggml-base.dll', 'ggml-cpu-x64.dll',
        'speech\speech.dll', 'speech\ggml.dll', 'speech\ggml-base.dll', 'speech\ggml-cpu-x64.dll') {
    Test-File (Join-Path $source $file)
}
$backends = @{ cpu = @(); cuda = @('ggml-cuda.dll'); vulkan = @('ggml-vulkan.dll') }
foreach ($backend in 'ggml-cuda.dll', 'ggml-vulkan.dll') {
    $present = Test-Path -LiteralPath (Join-Path $source $backend) -PathType Leaf
    if ($present -ne ($backends[$Variant] -contains $backend)) {
        throw "$Variant 版のビルドではありません: $backend が$(if ($present) { 'あります' } else { 'ありません' })"
    }
}
Test-File $SpeechLicense

# The VC++ runtime next to the EXE (app-local), with OpenMP for ggml's CPU
# backends: the app runs without the Visual C++ Redistributable.
if (-not $Redist) { throw 'VC++ ランタイムのフォルダーがありません。開発者コマンドプロンプトで実行するか -Redist を指定してください。' }
$crt = Get-ChildItem -LiteralPath (Join-Path $Redist 'x64') -Directory -Filter 'Microsoft.VC*.CRT' | Select-Object -First 1
$openmp = Get-ChildItem -LiteralPath (Join-Path $Redist 'x64') -Directory -Filter 'Microsoft.VC*.OpenMP' | Select-Object -First 1
if (-not $crt -or -not $openmp) { throw "VC++ ランタイムがありません: $Redist\x64" }
$runtime = @(Get-ChildItem -LiteralPath $crt.FullName -File | Where-Object { $_.Name -match '^(msvcp140.*|vcruntime140.*)\.dll$' }) +
    @(Get-Item -LiteralPath (Join-Path $openmp.FullName 'vcomp140.dll'))
foreach ($name in 'msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll', 'vcomp140.dll') {
    if (-not ($runtime.Name -contains $name)) { throw "VC++ ランタイムにありません: $name" }
}

$name = "WhisperCaption-WASAPI-$Version-$Variant"
$outputDir = [IO.Directory]::CreateDirectory($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)).FullName
$root = Join-Path $outputDir $name
$zip = "$root.zip"
foreach ($old in $root, $zip) { if (Test-Path -LiteralPath $old) { Remove-Item -LiteralPath $old -Recurse -Force } }
New-Item -ItemType Directory -Path (Join-Path $root 'speech') | Out-Null

Copy-Item -LiteralPath (Join-Path $source 'WhisperCaption-WASAPI.exe') -Destination $root
Get-ChildItem -LiteralPath $source -Filter '*.dll' -File | Copy-Item -Destination $root
Get-ChildItem -LiteralPath (Join-Path $source 'speech') -Filter '*.dll' -File | Copy-Item -Destination (Join-Path $root 'speech')
$runtime | Copy-Item -Destination $root
foreach ($file in 'scripts\setup.ps1', 'README.md', 'LICENSE') {
    Copy-Item -LiteralPath (Join-Path $repo $file) -Destination $root
}

$licenses = Join-Path $root 'licenses'
foreach ($entry in @(
        @{ Folder = 'whisper.cpp'; Files = @('third_party\whisper.cpp\LICENSE') },
        @{ Folder = 'darkmodelib'; Files = @('third_party\darkmodelib\LICENSE.md', 'third_party\darkmodelib\LICENSE-MIT.md',
            'third_party\darkmodelib\docs\LICENSE-PolyHook_2_0.md', 'third_party\darkmodelib\docs\LICENSE-UAHMenuBar.md',
            'third_party\darkmodelib\docs\LICENSE-win32-darkmode.md') })) {
    $folder = New-Item -ItemType Directory -Force -Path (Join-Path $licenses $entry.Folder)
    foreach ($file in $entry.Files) {
        $path = Join-Path $repo $file
        Test-File $path
        Copy-Item -LiteralPath $path -Destination $folder.FullName
    }
}
New-Item -ItemType Directory -Force -Path (Join-Path $licenses 'speech.cpp') | Out-Null
Copy-Item -LiteralPath $SpeechLicense -Destination (Join-Path $licenses 'speech.cpp\LICENSE')

# Compress-Archive fails when the path of the zip has [ or ]: write it elsewhere and move it.
$temporary = Join-Path ([IO.Path]::GetTempPath()) "$([guid]::NewGuid()).zip"
try {
    Compress-Archive -LiteralPath $root -DestinationPath $temporary
    [IO.File]::Move($temporary, $zip)
} finally {
    if (Test-Path -LiteralPath $temporary) { Remove-Item -LiteralPath $temporary }
}
Get-ChildItem -LiteralPath $root -Recurse -File |
    ForEach-Object { '{0,12:N0}  {1}' -f $_.Length, $_.FullName.Substring($root.Length + 1) }
Write-Host "作成しました: $zip ($('{0:N1}' -f ((Get-Item -LiteralPath $zip).Length / 1MB)) MB)"
