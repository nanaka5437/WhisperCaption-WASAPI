# Offline integration test. Only the download function is replaced.
$ErrorActionPreference = 'Stop'
$root = Join-Path ([IO.Path]::GetTempPath()) ('Wasapi-' + [guid]::NewGuid().ToString('N'))
$folder = Join-Path $root '字幕 テスト'
$server = Join-Path $folder 'llama.cpp'
$fixture = Join-Path $root 'fixture'
$ini = Join-Path $folder '字幕.TV.ini'
$setup = Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\scripts\setup.ps1') -Raw
$setup = $setup -replace '(?s)function Get-Verified.*?\r?\n}', @'
function Get-Verified($Url, $Path, $Hash) {
    if ($Path.EndsWith('.zip')) {
        Compress-Archive -Path (Join-Path $fixture '*') -DestinationPath $Path -Force
    } else {
        Set-Content -LiteralPath $Path -Value 'model'
    }
}
'@
if ($setup.Contains('curl.exe')) { throw 'Downloader replacement failed' }
$params = @{ Destination = $folder; ExeName = '字幕.TV.exe'; Backend = 'cpu'; Model = 'small' }
try {
    New-Item -ItemType Directory -Path $server, $fixture -Force | Out-Null
    foreach ($name in 'WhisperCaption-WASAPI.exe','whisper.dll','ggml.dll') {
        Set-Content -LiteralPath (Join-Path $root $name) -Value 'build'
    }
    Set-Content -LiteralPath "$server\custom.txt" -Value 'keep'
    Set-Content -LiteralPath "$fixture\llama-server.exe" -Value 'server'
    @'
[Audio]
Application="C:\日本語\再生.exe"
[Appearance]
Theme="dark"
[Translation]
; preserve me
Port="18765"
Enabled="0"
'@ | Set-Content -LiteralPath $ini -Encoding Unicode
    $run = [scriptblock]::Create($setup)
    & $run @params -Build $root
    if (!(Test-Path "$folder\字幕.TV.exe") -or !(Test-Path "$folder\whisper.dll")) { throw 'Build not copied' }
    $before = Get-Content -LiteralPath $ini -Raw
    if (!$before.Contains('Enabled="0"') -or !$before.Contains('Model="ggml-small.bin"')) { throw 'Recognition only' }
    try {
        & $run @params -Translation
        throw 'Incomplete package accepted'
    } catch {
        if ($_.Exception.Message -notlike '*llama-server.exe*') { throw }
    }
    foreach ($name in 'llama-server-impl.dll','llama.dll','llama-common.dll','mtmd.dll','ggml.dll','ggml-base.dll','ggml-cpu-x64.dll','libomp.dll') {
        Set-Content -LiteralPath (Join-Path $fixture $name) -Value 'dll'
    }
    $broken = $setup.Replace('[IO.Directory]::Move($stage, $server)', "throw 'Switch failed'")
    try {
        & ([scriptblock]::Create($broken)) @params -Translation
        throw 'Expected switch failure'
    } catch {
        if ($_.Exception.Message -ne 'Switch failed') { throw }
    }
    if (!(Test-Path "$server\custom.txt") -or (Get-Content -LiteralPath $ini -Raw) -ne $before) { throw 'Rollback failed' }
    & $run @params -Translation
    & $run @params -Translation
    $after = Get-Content -LiteralPath $ini -Raw
    foreach ($expected in 'C:\日本語\再生.exe','Theme="dark"','; preserve me','Port="18765"','Enabled="1"',
        'Server="llama.cpp\llama-server.exe"','ServerModel="models\translategemma-4b-it-Q4_K_M.gguf"') {
        if (!$after.Contains($expected)) { throw "Missing: $expected" }
    }
    if (!(Test-Path "$folder\llama-server-backup-*\custom.txt") -or (Test-Path "$folder\llama-server-new-*")) { throw 'Backup failed' }
    Write-Host 'PASS'
} finally {
    if ((Test-Path -LiteralPath $root) -and (Resolve-Path -LiteralPath $root).Path -eq $root) {
        Remove-Item -LiteralPath $root -Recurse -Force
    }
}
