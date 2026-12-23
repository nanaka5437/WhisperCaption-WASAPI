# Offline integration test. Only the download function is replaced.
$ErrorActionPreference = 'Stop'
$root = Join-Path ([IO.Path]::GetTempPath()) ('Wasapi-' + [guid]::NewGuid().ToString('N'))
$folder = Join-Path $root '字幕 テスト'
$server = Join-Path $folder 'llama.cpp'
$fixture = Join-Path $root 'fixture'
$ini = Join-Path $folder '字幕.TV.ini'
$setup = Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\scripts\setup.ps1') -Raw
$downloader = [regex]::Match($setup, '(?s)function Get-Verified.*?\r?\n}').Value
$setup = $setup -replace '(?s)function Get-Verified.*?\r?\n}', @'
function Get-Verified($Url, $Path, $Hash) {
    $script:downloadCalls.Add($Path) | Out-Null
    if ($Path.EndsWith('.zip')) {
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        if (Test-Path -LiteralPath $Path) { Remove-Item -LiteralPath $Path -Force }
        [IO.Compression.ZipFile]::CreateFromDirectory($fixture, $Path)
    } else {
        Set-Content -LiteralPath $Path -Value 'model'
    }
}
'@
if ($setup.Contains('curl.exe')) { throw 'Downloader replacement failed' }
$params = @{ Destination = $folder; ExeName = '字幕.TV.exe'; Backend = 'cpu'; Model = 'small' }
$script:downloadCalls = [System.Collections.Generic.List[string]]::new()
try {
    [IO.Directory]::CreateDirectory($server) | Out-Null
    [IO.Directory]::CreateDirectory($fixture) | Out-Null
    foreach ($name in 'WhisperCaption-WASAPI.exe','whisper.dll','ggml.dll','ggml-base.dll','ggml-cpu-x64.dll') {
        Set-Content -LiteralPath (Join-Path $root $name) -Value 'build'
    }
    Set-Content -LiteralPath (Join-Path $folder 'ggml-cuda.dll') -Value 'stale'
    Set-Content -LiteralPath (Join-Path $server 'custom.txt') -Value 'keep'
    Set-Content -LiteralPath (Join-Path $fixture 'llama-server.exe') -Value 'server'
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
    if (!(Test-Path -LiteralPath (Join-Path $folder '字幕.TV.exe')) -or !(Test-Path -LiteralPath (Join-Path $folder 'whisper.dll'))) { throw 'Build not copied' }
    if (Test-Path -LiteralPath (Join-Path $folder 'ggml-cuda.dll')) { throw 'Stale ggml backend DLL was not removed' }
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
    if (!(Test-Path -LiteralPath (Join-Path $server 'custom.txt')) -or (Get-Content -LiteralPath $ini -Raw) -ne $before) { throw 'Rollback failed' }

    $script:downloadCalls.Clear()
    & $run @params -Translation
    $firstRunZipCalls = @($script:downloadCalls | Where-Object { $_.EndsWith('.zip') }).Count
    if ($firstRunZipCalls -ne 1) { throw "Expected 1 ZIP download on first run, got $firstRunZipCalls" }
    if (Test-Path -LiteralPath (Join-Path $folder 'llama-server-download')) { throw 'Empty download directory was not cleaned up' }

    $script:downloadCalls.Clear()
    & $run @params -Translation
    $secondRunZipCalls = @($script:downloadCalls | Where-Object { $_.EndsWith('.zip') }).Count
    if ($secondRunZipCalls -ne 0) { throw "Expected 0 ZIP downloads on second run, got $secondRunZipCalls" }

    $after = Get-Content -LiteralPath $ini -Raw
    foreach ($expected in 'C:\日本語\再生.exe','Theme="dark"','; preserve me','Port="18765"','Enabled="1"',
        'Server="llama.cpp\llama-server.exe"','ServerModel="models\translategemma-4b-it-Q4_K_M.gguf"',
        'TranslationFormat="translategemma"') {
        if (!$after.Contains($expected)) { throw "Missing: $expected" }
    }

    # PLaMo 3 Translate replaces the model and the format, and the old TranslateGemma key goes.
    $plamoIni = $after.Replace('[Translation]', "[Translation]`r`nTranslateGemma=`"1`"")
    Set-Content -LiteralPath $ini -Value $plamoIni -Encoding Unicode -NoNewline
    & $run @params -Translation -TranslationModel plamo
    $plamo = Get-Content -LiteralPath $ini -Raw
    foreach ($expected in 'TranslationFormat="plamo"','ServerModel="models\plamo-3-translate-0.8b-Q4_K_M.gguf"','Port="18765"') {
        if (!$plamo.Contains($expected)) { throw "PLaMo INI missing: $expected" }
    }
    if ($plamo.Contains('TranslateGemma=')) { throw 'TranslateGemma was not removed' }
    if (!(Test-Path -LiteralPath (Join-Path $folder 'models\plamo-3-translate-0.8b-Q4_K_M.gguf'))) { throw 'PLaMo model not placed' }
    $backups = @(Get-ChildItem -LiteralPath $folder -Directory | Where-Object { $_.Name -like 'llama-server-backup-*' })
    if ($backups.Count -ne 1 -or !(Test-Path -LiteralPath (Join-Path $backups[0].FullName 'custom.txt'))) { throw 'Backup count or content mismatch' }
    if (@(Get-ChildItem -LiteralPath $folder -Directory | Where-Object { $_.Name -like 'llama-server-new-*' }).Count -ne 0) { throw 'Stale stage directory left behind' }

    # Parakeet: needs the build's speech folder, then sets its model.
    try {
        & $run @params -Parakeet
        throw 'Parakeet accepted without speech.dll'
    } catch {
        if ($_.Exception.Message -notlike '*speech.dll*') { throw }
    }
    $speechBuild = Join-Path $root 'speech'
    [IO.Directory]::CreateDirectory($speechBuild) | Out-Null
    foreach ($name in 'speech.dll','ggml.dll') { Set-Content -LiteralPath (Join-Path $speechBuild $name) -Value 'speech' }
    $parakeetIni = (Get-Content -LiteralPath $ini -Raw).Replace('[Recognition]', "[Recognition]`r`nVadModel=`"old.gguf`"")
    Set-Content -LiteralPath $ini -Value $parakeetIni -Encoding Unicode -NoNewline
    & $run @params -Build $root -Parakeet
    $parakeet = Get-Content -LiteralPath $ini -Raw
    if (!$parakeet.Contains('Model="parakeet-tdt_ctc-0.6B-ja-Q8_0.gguf"')) { throw 'Parakeet model not set' }
    if ($parakeet.Contains('VadModel=')) { throw 'VadModel was not reset' }
    foreach ($name in 'parakeet-tdt_ctc-0.6B-ja-Q8_0.gguf','silero-vad-309K-v6.2-F32.gguf','speech\speech.dll','speech\ggml.dll') {
        if (!(Test-Path -LiteralPath (Join-Path $folder $name))) { throw "Parakeet file not placed: $name" }
    }
    # A build without speech.cpp takes its DLLs away.
    Remove-Item -LiteralPath $speechBuild -Recurse -Force
    & $run @params -Build $root
    if (Test-Path -LiteralPath (Join-Path $folder 'speech')) { throw 'Stale speech folder was not removed' }
    if (!(Get-Content -LiteralPath $ini -Raw).Contains('Model="ggml-small.bin"')) { throw 'Whisper model not restored' }

    # Bracket path + bracket EXE name + fresh INI defaults
    $bracketFolder = Join-Path $root '字幕 [v2]'
    & $run -Destination $bracketFolder -ExeName '字幕[1].exe' -Build $root -Backend 'cpu' -Model 'small' -Translation
    $freshIni = Get-Content -LiteralPath (Join-Path $bracketFolder '字幕[1].ini') -Raw
    foreach ($expected in 'Model="ggml-small.bin"','Port="18082"','TargetLanguage="ja"','Model="local"','ServerArgs="-c 2048 -np 1 -ngl 99 --jinja"') {
        if (!$freshIni.Contains($expected)) { throw "Fresh INI missing: $expected" }
    }

    # Legacy translation.ini migration
    $legacyFolder = Join-Path $root 'legacy'
    [IO.Directory]::CreateDirectory($legacyFolder) | Out-Null
    @'
[Translation]
Port="19090"
TargetLanguage="en"
'@ | Set-Content -LiteralPath (Join-Path $legacyFolder 'translation.ini') -Encoding Unicode
    & $run -Destination $legacyFolder -Build $root -Backend 'cpu' -Model 'small' -Translation
    $migratedIni = Get-Content -LiteralPath (Join-Path $legacyFolder 'WhisperCaption-WASAPI.ini') -Raw
    if (!$migratedIni.Contains('Port="19090"') -or !$migratedIni.Contains('TargetLanguage="en"')) { throw 'Legacy translation.ini was not migrated' }

    # The real downloader with a fake curl.exe: a lost connection keeps the .part,
    # and only a server that cannot resume starts over.
    & {
        . ([scriptblock]::Create($downloader))
        function Test-Hash([string]$Path, [string]$Hash) {
            (Test-Path -LiteralPath $Path) -and (Get-Content -LiteralPath $Path -Raw) -eq $Hash
        }
        function Start-Sleep { }
        function curl.exe {
            $part = $args[[array]::IndexOf($args, '-o') + 1]
            $had = if (Test-Path -LiteralPath $part) { Get-Content -LiteralPath $part -Raw } else { '' }
            $step = $script:curlSteps.Dequeue()
            if ($step.Data) { [IO.File]::WriteAllText($part, $had + $step.Data) }
            $global:LASTEXITCODE = $step.Exit
            $step.Http
        }
        $target = Join-Path $root 'download.bin'
        $script:curlSteps = [System.Collections.Generic.Queue[object]]::new()
        $script:curlSteps.Enqueue(@{ Data = 'AB'; Exit = 18; Http = '200' })
        $script:curlSteps.Enqueue(@{ Data = 'CD'; Exit = 0; Http = '206' })
        Get-Verified 'x' $target 'ABCD'
        if ((Get-Content -LiteralPath $target -Raw) -ne 'ABCD') { throw 'Download was not resumed' }
        Remove-Item -LiteralPath $target

        [IO.File]::WriteAllText("$target.part", 'stale')
        $script:curlSteps.Enqueue(@{ Exit = 22; Http = '416' })
        $script:curlSteps.Enqueue(@{ Data = 'ABCD'; Exit = 0; Http = '200' })
        Get-Verified 'x' $target 'ABCD'
        Remove-Item -LiteralPath $target

        [IO.File]::WriteAllText("$target.part", 'AB')
        $script:curlSteps.Enqueue(@{ Exit = 22; Http = '503' })
        try { Get-Verified 'x' $target 'ABCD'; $failed = $false } catch { $failed = $true }
        if (-not $failed -or (Get-Content -LiteralPath "$target.part" -Raw) -ne 'AB') { throw 'Partial download was not kept' }
        Remove-Item -LiteralPath "$target.part"
    }

    Write-Host 'PASS'
} finally {
    if ((Test-Path -LiteralPath $root) -and (Resolve-Path -LiteralPath $root).ProviderPath -eq $root) {
        Remove-Item -LiteralPath $root -Recurse -Force
    }
}
