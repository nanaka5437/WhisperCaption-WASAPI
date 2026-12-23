<#
.SYNOPSIS
WhisperCaption-WASAPI の音声認識モデルと、任意で翻訳サーバー・翻訳モデルを取得します。
.DESCRIPTION
対象のアプリを終了して実行してください。配布版ではスクリプトと同じフォルダー、
リポジトリの scripts からは out が既定です。-Build には EXE と DLL のあるフォルダーを指定します。
.EXAMPLE
powershell -ExecutionPolicy Bypass -File .\scripts\setup.ps1 -Destination .\out\cuda -Translation
.EXAMPLE
powershell -ExecutionPolicy Bypass -File .\setup.ps1 -Model small -Backend cpu -Translation
.EXAMPLE
powershell -ExecutionPolicy Bypass -File .\setup.ps1 -Parakeet
    # Whisper の代わりに Parakeet (日本語専用) と Silero VAD のモデルを使う。-Model は無視する
#>
[CmdletBinding()]
param(
    [string]$Destination,
    [string]$ExeName = 'WhisperCaption-WASAPI.exe',
    [string]$Build,
    # Whisper のモデル。GPU なら large-v3-turbo-q5_0、CPU だけなら small か medium
    [ValidateSet('large-v3-turbo-q5_0', 'large-v3-turbo-q8_0', 'large-v3-turbo', 'medium', 'small')]
    [string]$Model = 'large-v3-turbo-q5_0',
    # Whisper の代わりに Parakeet (日本語専用。CPU でも速い) を使う。speech.cpp 入りのビルドが必要
    [switch]$Parakeet,
    # llama-server と翻訳モデルも用意し、翻訳を有効にする
    [switch]$Translation,
    # 翻訳モデル。translategemma は TranslateGemma 4B、plamo は PLaMo 3 Translate 0.8B
    # (小さく CPU だけでも速い。PLaMo Community License: 商用利用には条件あり)
    [ValidateSet('translategemma', 'plamo')]
    [string]$TranslationModel = 'translategemma',
    # llama-server の種類。auto は NVIDIA のドライバーから CUDA 13.5 / 12.4 を選び、それ以外は Vulkan
    [ValidateSet('auto', 'cuda-13.5', 'cuda-12.4', 'vulkan', 'cpu')]
    [string]$Backend = 'auto'
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$PSNativeCommandUseErrorActionPreference = $false

# Pinned downloads. Update the build and the hashes together.
$LlamaBuild = 'b13171'
$LlamaRelease = "https://github.com/ggml-org/llama.cpp/releases/download/$LlamaBuild"
$WhisperModels = @{
    'large-v3-turbo-q5_0' = '394221709cd5ad1f40c46e6031ca61bce88931e6e088c188294c6d5a55ffa7e2'
    'large-v3-turbo-q8_0' = '317eb69c11673c9de1e1f0d459b253999804ec71ac4c23c17ecf5fbe24e259a1'
    'large-v3-turbo'      = '1fc70f774d38eb169993ac391eea357ef47c88757ef72ee5943879b7e8e2bc69'
    'medium'              = '6c14d5adee5f86394037b4e4e8b59f1673b6cee10e3cf0b11bbdbee79c156208'
    'small'               = '1be3a9b2063867b937e64e2ec7483364a79917e157fa98c5d94b5c1fffea987b'
}
# Parakeet TDT-CTC 0.6B ja (NVIDIA, CC-BY-4.0) and Silero VAD (MIT) in
# speech.cpp's GGUF format, at pinned revisions.
$ParakeetModels = @(
    @{ Name = 'parakeet-tdt_ctc-0.6B-ja-Q8_0.gguf'
       Url  = 'https://huggingface.co/sakasegawa/parakeet-tdt_ctc-0.6b-ja-GGUF/resolve/a9bbd064d7bfb57804f5a919bb0446292e600e0d/parakeet-tdt_ctc-0.6B-ja-Q8_0.gguf'
       Hash = '6ff90c5240f0778dfb44816916eb3c8e634645e120170d6ae43c0f50a11d79d0' },
    @{ Name = 'silero-vad-309K-v6.2-F32.gguf'
       Url  = 'https://huggingface.co/sakasegawa/silero-vad-GGUF/resolve/7fcb7aa2a70c312f8579fc987b3e1cdecf9321ca/silero-vad-309K-v6.2-F32.gguf'
       Hash = '2fc312514e5fc4fa4ffd02b25c76a4853fa4130e8fb9777d01502183b01238cb' }
)
$LlamaPackages = @{
    'cuda-13.5' = @(
        @{ Name = "llama-$LlamaBuild-bin-win-cuda-13.5-x64.zip"; Hash = 'a3dda258640781774c571ad944708a854f8058970c5a64494c8e9af7d13b106a' },
        @{ Name = 'cudart-llama-bin-win-cuda-13.5-x64.zip'; Hash = 'c2bf4cc202bfbaaa7a0b75f5082457c3811326947bb216059b72839d844e9cba' })
    'cuda-12.4' = @(
        @{ Name = "llama-$LlamaBuild-bin-win-cuda-12.4-x64.zip"; Hash = 'eeb76673d161f9711eccc069628d922ed2e21447f9204908a8b51c48bf07207b' },
        @{ Name = 'cudart-llama-bin-win-cuda-12.4-x64.zip'; Hash = '8c79a9b226de4b3cacfd1f83d24f962d0773be79f1e7b75c6af4ded7e32ae1d6' })
    'vulkan'    = @(
        @{ Name = "llama-$LlamaBuild-bin-win-vulkan-x64.zip"; Hash = '71436f810fce3195ce5f90603184cc14da31f5401c60d1624ef8c723ff74a0cd' })
    'cpu'       = @(
        @{ Name = "llama-$LlamaBuild-bin-win-cpu-x64.zip"; Hash = '5d91f747a77f5418ba825ec7f6b7a51c31fdbada720a51ad6ba3c3982525fbef' })
}
$TranslationModels = @{
    'translategemma' = @{
        Label = 'TranslateGemma'
        Name  = 'translategemma-4b-it-Q4_K_M.gguf'
        Url   = 'https://huggingface.co/bullerwins/translategemma-4b-it-GGUF/resolve/main/translategemma-4b-it-Q4_K_M.gguf'
        Hash  = '7f7357c14abd9da4eb200b38b05da502cd6e10d7e1d403fbc9f78c19f3209b72'
    }
    'plamo' = @{
        Label = 'PLaMo 3 Translate'
        Name  = 'plamo-3-translate-0.8b-Q4_K_M.gguf'
        Url   = 'https://huggingface.co/pfnet/plamo-3-translate-0.8b-GGUF/resolve/437115d67f543bcf630eac1cdc0735f8cdee4b2e/plamo-3-translate-0.8b-Q4_K_M.gguf'
        Hash  = '70891ec70dc7ab4205745a38307867c2881b99239f20327927633abfe4bc9ec6'
    }
}
$Translator = $TranslationModels[$TranslationModel]

function Test-Hash([string]$Path, [string]$Hash) {
    (Test-Path -LiteralPath $Path -PathType Leaf) -and (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -eq $Hash
}

# Downloads to Path, unless a file with the hash is there. A partial download
# (.part) is resumed, and the file is renamed only after the hash matches.
function Get-Verified([string]$Url, [string]$Path, [string]$Hash) {
    if (Test-Hash $Path $Hash) {
        Write-Host "  そのまま使います: $(Split-Path $Path -Leaf)"
        return
    }
    if (-not (Get-Command curl.exe -ErrorAction SilentlyContinue)) {
        throw 'curl.exe が見つかりません。Windows 10 バージョン 1803 以降で実行してください。'
    }
    Write-Host "  ダウンロード中: $(Split-Path $Path -Leaf)"
    $part = "$Path.part"
    for ($attempt = 1; ; ++$attempt) {
        $http = & curl.exe -fL --retry 3 -C - -s -S -w "%{http_code}" -o $part $Url
        $code = $LASTEXITCODE
        if ($code -eq 0) { break }
        # A server that cannot resume (curl 33, HTTP 416): start over. After any
        # other failure, such as a lost connection, keep the .part to resume it.
        $restart = $code -eq 33 -or ($code -eq 22 -and "$http" -match "416$")
        if ($attempt -ge 4 -or ($code -eq 22 -and -not $restart)) {
            throw "ダウンロードに失敗しました。もう一度実行すると続きから再開します: $Url"
        }
        if ($restart) { Remove-Item -LiteralPath $part -ErrorAction SilentlyContinue }
        else { Start-Sleep -Seconds 2 }
    }
    if (-not (Test-Hash $part $Hash)) {
        Remove-Item -LiteralPath $part
        throw "SHA-256 が一致しません: $Url"
    }
    Move-Item -LiteralPath $part -Destination $Path -Force
}

function Expand-ZipLiteral([string]$ArchivePath, [string]$DestinationPath) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $fullDest = [IO.Path]::GetFullPath($DestinationPath)
    if (-not $fullDest.EndsWith([IO.Path]::DirectorySeparatorChar)) {
        $fullDest += [IO.Path]::DirectorySeparatorChar
    }
    $zip = [IO.Compression.ZipFile]::OpenRead($ArchivePath)
    try {
        foreach ($entry in $zip.Entries) {
            $target = [IO.Path]::GetFullPath((Join-Path $fullDest $entry.FullName))
            if (-not $target.StartsWith($fullDest, [StringComparison]::OrdinalIgnoreCase)) {
                throw "アーカイブに不正なパスが含まれています: $($entry.FullName)"
            }
            if ([string]::IsNullOrEmpty($entry.Name)) {
                [IO.Directory]::CreateDirectory($target) | Out-Null
            } else {
                $parent = [IO.Path]::GetDirectoryName($target)
                if ($parent) { [IO.Directory]::CreateDirectory($parent) | Out-Null }
                [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $target, $true)
            }
        }
    } finally {
        $zip.Dispose()
    }
}

function Select-Backend {
    if ($Backend -ne 'auto') { return $Backend.ToLowerInvariant() }
    $smi = Get-Command nvidia-smi.exe -ErrorAction SilentlyContinue
    if ($smi) {
        # Collect all output first: Select-Object -First 1 in the pipeline stops
        # nvidia-smi early in Windows PowerShell, and $LASTEXITCODE becomes -1.
        $output = @(& $smi.Source --query-gpu=driver_version --format=csv,noheader 2>$null)
        $driver = $output | Select-Object -First 1
        if ($LASTEXITCODE -eq 0 -and $driver -match '^(\d+)(?:\.(\d+))?') {
            $major = [int]$Matches[1]
            $minor = if ($Matches[2]) { [int]$Matches[2] } else { 0 }
            # CUDA 13 needs the R580 driver or later; CUDA 12.x requires R525 (527.41+).
            if ($major -ge 580) { return 'cuda-13.5' }
            if ($major -gt 527 -or ($major -eq 527 -and $minor -ge 41)) { return 'cuda-12.4' }
        }
    }
    return 'vulkan'
}


if (-not $Destination) {
    $Destination = $PSScriptRoot
    if ((Split-Path $PSScriptRoot -Leaf) -eq 'scripts' -and
        (Test-Path -LiteralPath (Join-Path $PSScriptRoot '..\CMakeLists.txt'))) {
        $Destination = Join-Path $PSScriptRoot '..\out'
    }
}
if ($ExeName -notmatch '^[^\\/:*?"<>|]+\.exe$') { throw 'ExeName には EXE のファイル名だけを指定してください。' }
if ($Build) {
    $source = (Resolve-Path -LiteralPath $Build).ProviderPath
    $built = Join-Path $source 'WhisperCaption-WASAPI.exe'
    foreach ($file in 'WhisperCaption-WASAPI.exe', 'whisper.dll', 'ggml.dll', 'ggml-base.dll') {
        if (-not (Test-Path -LiteralPath (Join-Path $source $file) -PathType Leaf)) { throw "ビルド結果がありません: $file" }
    }
    if (-not (Get-ChildItem -LiteralPath $source -Filter 'ggml-cpu-*.dll' -File)) {
        throw 'ビルド結果がありません: ggml-cpu-*.dll'
    }
    [IO.Directory]::CreateDirectory($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)) | Out-Null
}
$folder = (Resolve-Path -LiteralPath $Destination).ProviderPath
$app = Join-Path $folder $ExeName
$ini = [IO.Path]::ChangeExtension($app, '.ini')
$server = Join-Path $folder 'llama.cpp'
$serverExe = Join-Path $server 'llama-server.exe'
$appProcessPattern = [Management.Automation.WildcardPattern]::Escape([IO.Path]::GetFileNameWithoutExtension($app))
if (Get-Process -Name $appProcessPattern, 'llama-server' -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $app -or ($Translation -and $_.Path -eq $serverExe) }) {
    throw '対象のアプリと翻訳サーバーを終了してから実行してください。'
}
if ($Build) {
    $scriptTarget = Join-Path $folder 'setup.ps1'
    if ($PSCommandPath -and $PSCommandPath -ne $scriptTarget) {
        Copy-Item -LiteralPath $PSCommandPath -Destination $scriptTarget -Force
    }
    if ($built -ne $app) { Copy-Item -LiteralPath $built -Destination $app -Force }
    $sourceDlls = @(Get-ChildItem -LiteralPath $source -Filter '*.dll' -File)
    $sourceNames = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($dll in $sourceDlls) {
        [void]$sourceNames.Add($dll.Name)
        if ($dll.FullName -ne (Join-Path $folder $dll.Name)) {
            Copy-Item -LiteralPath $dll.FullName -Destination $folder -Force
        }
    }
    # speech.cpp's DLLs (Parakeet) have a folder of their own: its ggml is not
    # whisper.cpp's. The destination gets the build's set, or none.
    $speechSource = Join-Path $source 'speech'
    $speechTarget = Join-Path $folder 'speech'
    if ($speechSource -ne $speechTarget) {
        if (Test-Path -LiteralPath $speechTarget) { Remove-Item -LiteralPath $speechTarget -Recurse -Force }
        if (Test-Path -LiteralPath (Join-Path $speechSource 'speech.dll') -PathType Leaf) {
            [IO.Directory]::CreateDirectory($speechTarget) | Out-Null
            Copy-Item -Path (Join-Path ([Management.Automation.WildcardPattern]::Escape($speechSource)) '*.dll') -Destination $speechTarget -Force
        }
    }
    if ($source -ne $folder) {
        # A ggml backend from another build (ggml-cuda.dll, ggml-vulkan.dll) may not
        # match the new ggml-base.dll, so the destination gets the build's backends only.
        foreach ($stale in Get-ChildItem -LiteralPath $folder -Filter 'ggml-*.dll' -File) {
            if (-not $sourceNames.Contains($stale.Name)) {
                Remove-Item -LiteralPath $stale.FullName -Force
                Write-Host "ビルドにない $($stale.Name) を削除しました"
            }
        }
    }
}
if (-not (Test-Path -LiteralPath $app -PathType Leaf)) { throw "対象の EXE がありません: $app" }

if ($Parakeet) {
    if (-not (Test-Path -LiteralPath (Join-Path $folder 'speech\speech.dll') -PathType Leaf)) {
        throw "Parakeet 用の speech.dll がありません: $(Join-Path $folder 'speech')。speech.cpp 入りのビルドを -Build でコピーしてください。"
    }
    Write-Host 'Parakeet と Silero VAD のモデル'
    foreach ($file in $ParakeetModels) {
        Get-Verified $file.Url (Join-Path $folder $file.Name) $file.Hash
    }
    $modelFile = $ParakeetModels[0].Name
} else {
    Write-Host "Whisper のモデル ($Model)"
    $modelFile = "ggml-$($Model.ToLowerInvariant()).bin"
    Get-Verified "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/$modelFile" (Join-Path $folder $modelFile) $WhisperModels[$Model]
}

if ($Translation) {
    $models = Join-Path $folder 'models'
    [IO.Directory]::CreateDirectory($models) | Out-Null
    Write-Host $Translator.Label
    Get-Verified $Translator.Url (Join-Path $models $Translator.Name) $Translator.Hash
    $kind = Select-Backend
    Write-Host "llama-server ($LlamaBuild, $kind)"
    $stamp = Join-Path $server 'WhisperCaption-setup.txt'
    $version = "$LlamaBuild $kind"
    $required = @('llama-server.exe','llama-server-impl.dll','llama.dll','llama-common.dll','mtmd.dll','ggml.dll','ggml-base.dll','ggml-cpu-x64.dll','libomp.dll')
    if ($kind -like 'cuda-*') {
        $major = $kind.Split('-')[1].Split('.')[0]
        $required += @('ggml-cuda.dll',"cublas64_$major.dll","cublasLt64_$major.dll","cudart64_$major.dll")
    } elseif ($kind -eq 'vulkan') { $required += 'ggml-vulkan.dll' }
    function Test-ServerFiles([string]$dir) {
        foreach ($file in $required) {
            if (-not (Test-Path -LiteralPath (Join-Path $dir $file) -PathType Leaf)) { return $false }
        }
        return $true
    }
    if ((Test-Path -LiteralPath $stamp -PathType Leaf) -and ([string](Get-Content -LiteralPath $stamp -Raw)).Trim() -eq $version -and
            (Test-ServerFiles $server)) {
        Write-Host "  そのまま使います: $version"
    } else {
        $download = Join-Path $folder 'llama-server-download'
        [IO.Directory]::CreateDirectory($download) | Out-Null
        foreach ($package in $LlamaPackages[$kind]) {
            Get-Verified "$LlamaRelease/$($package.Name)" (Join-Path $download $package.Name) $package.Hash
        }
        # Stage on the same volume. Directory.Move fails if the destination already exists.
        $id = [guid]::NewGuid().ToString('N')
        $stage = Join-Path $folder "llama-server-new-$id"
        $backup = Join-Path $folder "llama-server-backup-$id"
        [IO.Directory]::CreateDirectory($stage) | Out-Null
        $existing = Test-Path -LiteralPath $server -PathType Container
        $moved = $false
        $committed = $false
        try {
            foreach ($package in $LlamaPackages[$kind]) {
                Expand-ZipLiteral (Join-Path $download $package.Name) $stage
            }
            if (-not (Test-ServerFiles $stage)) {
                throw "展開したフォルダーに llama-server.exe または必要な DLL がありません: $stage"
            }
            Set-Content -LiteralPath (Join-Path $stage 'WhisperCaption-setup.txt') -Value $version -Encoding ASCII
            if ($existing) {
                [IO.Directory]::Move($server, $backup)
                $moved = $true
            }
            [IO.Directory]::Move($stage, $server)
            $committed = $true
        } finally {
            if (-not $committed) {
                # Put the previous installation back even on Ctrl+C (PipelineStoppedException).
                if ($moved) {
                    try {
                        [IO.Directory]::Move($backup, $server)
                    } catch {
                        Write-Warning "旧フォルダーの復元に失敗しました ($backup): $($_.Exception.Message)"
                    }
                }
                if ((Test-Path -LiteralPath $stage) -and (Resolve-Path -LiteralPath $stage).ProviderPath -eq $stage) {
                    Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction Continue
                }
            }
        }
        if ($existing) { Write-Host "  旧フォルダーを保存しました: $backup" }
        foreach ($package in $LlamaPackages[$kind]) {
            Remove-Item -LiteralPath (Join-Path $download $package.Name) -ErrorAction Continue
        }
        if (-not (Get-ChildItem -LiteralPath $download -Force -ErrorAction SilentlyContinue)) {
            Remove-Item -LiteralPath $download -ErrorAction SilentlyContinue
        }
        Write-Host "  展開しました: $server"
    }

}

# Update a copy so a failed write cannot leave the active profile half updated.
if (-not ('WasapiSetup.Profile' -as [type])) {
Add-Type -Namespace WasapiSetup -Name Profile -MemberDefinition @'
[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
public static extern bool WritePrivateProfileString(string section, string key, string value, string file);
[DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
public static extern uint GetPrivateProfileString(string section, string key, string fallback, System.Text.StringBuilder text, uint size, string file);
'@
}
$tempIni = Join-Path $folder ([guid]::NewGuid().ToString('N') + '.ini')
function Set-ProfileValue($section, $key, $value, [switch]$DefaultOnly) {
    if ($DefaultOnly) {
        $text = [Text.StringBuilder]::new(32)
        if ([WasapiSetup.Profile]::GetPrivateProfileString($section, $key, '', $text, 32, $tempIni)) { return }
    }
    if (-not [WasapiSetup.Profile]::WritePrivateProfileString($section, $key, ('"' + $value + '"'), $tempIni)) {
        throw "INI の更新に失敗しました: $section / $key"
    }
}
try {
    $legacy = Join-Path $folder 'translation.ini'
    if (Test-Path -LiteralPath $ini) {
        [IO.File]::Copy($ini, $tempIni)
    } elseif (Test-Path -LiteralPath $legacy) {
        [IO.File]::Copy($legacy, $tempIni)
    } else {
        [IO.File]::WriteAllText($tempIni, '', [Text.Encoding]::Unicode)
    }
    Set-ProfileValue Recognition Model $modelFile
    # The app's default VadModel is the one downloaded here.
    [WasapiSetup.Profile]::WritePrivateProfileString('Recognition', 'VadModel',
        [System.Management.Automation.Language.NullString]::Value, $tempIni) | Out-Null
    if ($Translation) {
        Set-ProfileValue Translation Enabled '1'
        Set-ProfileValue Translation TranslationFormat $TranslationModel
        # TranslateGemma=1 of earlier versions is replaced by TranslationFormat.
        [WasapiSetup.Profile]::WritePrivateProfileString('Translation', 'TranslateGemma',
            [System.Management.Automation.Language.NullString]::Value, $tempIni) | Out-Null
        Set-ProfileValue Translation Server 'llama.cpp\llama-server.exe'
        Set-ProfileValue Translation ServerModel ('models\' + $Translator.Name)
        Set-ProfileValue Translation Port '18082' -DefaultOnly
        Set-ProfileValue Translation TargetLanguage 'ja' -DefaultOnly
        Set-ProfileValue Translation Model 'local' -DefaultOnly
        Set-ProfileValue Translation ServerArgs '-c 2048 -np 1 -ngl 99 --jinja' -DefaultOnly
    }
    [WasapiSetup.Profile]::WritePrivateProfileString(
        [System.Management.Automation.Language.NullString]::Value,
        [System.Management.Automation.Language.NullString]::Value,
        [System.Management.Automation.Language.NullString]::Value,
        $tempIni) | Out-Null
    if (Test-Path -LiteralPath $ini) { [IO.File]::Replace($tempIni, $ini, [System.Management.Automation.Language.NullString]::Value) }
    else { [IO.File]::Move($tempIni, $ini) }
} finally {
    if (Test-Path -LiteralPath $tempIni) { Remove-Item -LiteralPath $tempIni }
}
Write-Host "設定を更新しました: $ini"
