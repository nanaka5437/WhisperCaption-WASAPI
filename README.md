# WhisperCaption WASAPI

Windows の再生音をローカルの whisper.cpp で文字起こしし、画面下部にライブ字幕を表示する Windows 10/11 x64 アプリです。Windows 10 はバージョン 1703 以降が必要です。

## ビルド

Visual Studio の C++ デスクトップ開発環境、Windows SDK 10.0.22000 以降、CMake が必要です。Visual Studio の x64 開発者コマンドプロンプトで実行します。

```powershell
git submodule update --init
cmake -S . -B build -A x64
cmake --build build --config Release
.\build\Release\WhisperCaption-WASAPI.exe
```

Ninja を使う場合は、構成を `cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release` に変更します。実行ファイルは `build` 直下に生成されます。モデルは別途 [whisper.cpp 向け GGML モデル](https://huggingface.co/ggerganov/whisper.cpp)を用意してください。

CPU ビルドが既定です。NVIDIA CUDA を使う場合は CUDA Toolkit を導入し、CMake の構成時に `-DGGML_CUDA=ON` を追加します。

AMD や Intel の GPU・APU（NVIDIA も可）で使う場合は [Vulkan SDK](https://vulkan.lunarg.com/sdk/home) を導入し、`-DGGML_VULKAN=ON` を追加します。`ggml-vulkan.dll` は実行時に読み込まれ、グラフィックドライバーに含まれる Vulkan ドライバーを使います。Vulkan ドライバーのない PC や `GPU を使う` をオフにした場合は CPU で認識します。CUDA 版と同様に、Vulkan 版も別フォルダーにビルドして配置してください。

日本語専用の Parakeet エンジンを入れる場合は、[speech.cpp](https://github.com/nyosegawa/speech.cpp)（MIT）の Windows 用リリース `speech-<版>-windows-x64-vulkan.zip` を展開し、構成時に `-DSPEECH_CPP_DIR=<展開したフォルダー>` を追加します。speech.cpp の DLL は EXE の隣の `speech\` フォルダーに置かれます。speech.cpp は whisper.cpp と同じ名前の `ggml.dll` を持つため、1 つのプロセスではどちらか一方のエンジンだけを使えます。エンジンを切り替えたときはアプリを再起動してください。

テストはビルド後に `ctest --test-dir build -C Release --output-on-failure` で実行します（Ninja の場合は `-C Release` を省略します）。構成時に `-DWHISPERCAPTION_TEST_MODEL=<英語または多言語の ggml モデル>` を指定すると、whisper.cpp 付属の `jfk.wav` を 48 kHz の音声として認識に流す結合テスト（`transcribe` と、音声が途切れても直前の発話を確定することを確かめる `transcribe_gap`）も追加されます。`-DWHISPERCAPTION_TEST_SPEECH_MODEL`、`_VAD`、`_WAV`、`_EXPECT` を指定すると、Parakeet で日本語の WAV を認識する `transcribe_speech` も追加されます。さらに `-DWHISPERCAPTION_TEST_SPEECH_GAP=<秒>;<語>` を指定すると、その秒数で音声を途切れさせても直前の語を確定することを確かめるテストも追加されます。

### リリース

`v1.0.0` のようなタグ `v*` をプッシュすると、GitHub Actions の Release ワークフロー（`.github/workflows/release.yml`）が CPU 版・CUDA 版・Vulkan 版をビルドします。どの版も speech.cpp を含むので、Parakeet も使えます。できた `WhisperCaption-WASAPI-<タグ>-<cpu|cuda|vulkan>.zip` は、`SHA256SUMS.txt` と一緒に GitHub のリリースとして公開されます。`v1.0.0-beta1` のように `-` を含むタグはプレリリースになります。Actions の画面から手動で実行した場合は、zip をワークフローの成果物として残すだけで、リリースは作りません。

zip の中身は `scripts\package.ps1` がまとめます。中身は EXE と DLL、`speech\`、VC++ ランタイム、`setup.ps1`、README、ライセンスです。手元のビルドからも、開発者コマンドプロンプトで同じ zip を作れます。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\package.ps1 -Build .\build -Variant cpu -Version dev -SpeechLicense <speech.cpp の LICENSE>
```

## モデルと翻訳サーバーのセットアップ

アプリを終了し、EXE と同じフォルダーの PowerShell で実行します（`setup.ps1` は Windows 10 バージョン 1803 以降に標準搭載の `curl.exe` を使用します）。音声認識だけの場合は最初の例、翻訳も使う場合は次の例を選びます。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\setup.ps1 -Model small
powershell -NoProfile -ExecutionPolicy Bypass -File .\setup.ps1 -Model large-v3-turbo-q8_0 -Translation
```

リポジトリから実行するときは配置先を指定できます。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\setup.ps1 -Destination .\out\cuda -Translation
```

- `-Model` は `large-v3-turbo-q5_0`（既定）、`large-v3-turbo-q8_0`、`large-v3-turbo`、`medium`、`small` から選択します。EXE の隣に配置し、選択モデルを更新します。
- `-Parakeet` は Whisper の代わりに [Parakeet TDT-CTC 0.6B ja](https://huggingface.co/nvidia/parakeet-tdt_ctc-0.6b-ja)（NVIDIA、CC-BY-4.0）の Q8_0 と、発話の区間を見つける [Silero VAD](https://github.com/snakers4/silero-vad)（MIT）を speech.cpp の GGUF 形式で配置し、Parakeet を使う設定にします。日本語専用で、CPU でも軽く動きます。speech.cpp 入りのビルドが必要です。`-Model` は無視します。
- `-Translation` は llama.cpp b13171 を `llama.cpp\` に、翻訳モデルを `models\` に配置し、自動起動と翻訳を有効にします。翻訳モデルは `-TranslationModel` で選びます。既定は TranslateGemma 4B Q4_K_M（約 2.5 GB）で、`plamo` は [PLaMo 3 Translate 0.8B](#plamo-3-translate-を使う) Q4_K_M（約 0.57 GB）です。既存のポートと翻訳先は維持します。新規設定はポート 18082、翻訳先 ja です。省略時は翻訳設定を変更しません。
- `-Backend` は翻訳サーバー用です。`auto`（既定）は NVIDIA ドライバーに応じて `cuda-13.5`（R580 以降）または `cuda-12.4`（527.41 以降）を選び、未対応ドライバーや非 NVIDIA 環境では `vulkan` を選びます。`cpu` も指定できます。Whisper 用 CUDA ランタイムは別途必要です。
- `-ExeName 字幕.TV.exe` のように改名した EXE を指定できます。モデルとサーバーの相対パスを EXE と同名の INI に保存します。
- `-Build .\build\Release` は EXE と DLL（speech.cpp 入りなら `speech\` も）を配置先へコピーし、別フォルダーへ再配置する場合はビルド元に存在しない古い `ggml-*.dll` と `speech\` を削除します。Ninja の場合は実際に EXE があるフォルダーを指定します。リポジトリの `scripts\setup.ps1` の既定の配置先は `out` です。

ダウンロードは SHA-256 で検証し、ハッシュの合う既存モデルは再利用します。同じ版とバックエンドをセットアップ済みで必要なファイルがある場合はサーバーを再利用します。手動配置したサーバーなどを入れ替えるときは、以前のフォルダーを `llama-server-backup-*` に残します。不要になったバックアップは手動で削除できます。

## 使い方

1. `参照…` で音声認識モデルを選択します。Whisper は `.bin`、Parakeet は `.gguf` です。実行ファイルと同じ場所に `ggml-base.bin` があれば自動で入力されます。日本語や自動検出には多言語モデルを使ってください。Parakeet は認識言語の設定によらず日本語を認識します。
2. 出力デバイスと認識言語を選択し、`開始` を押します。字幕は操作ウィンドウのあるモニターの下部に出ます。字幕ウィンドウ上でのクリックは背後のアプリに届きます。
3. 出力先を変える場合は停止し、`更新` で一覧を読み直してから再開します。`Windows の既定の出力` を選んだ場合は、実行中に Windows の既定が変わると新しい出力に自動で切り替わります。

特定のソフトの音声だけを取り込む場合は、認識を停止してから `ソフトを選択…` を押します。開いているウィンドウや音声セッションの一覧からソフトを選び、認識を開始します。対象は選択したプロセスとその子プロセスです。ブラウザーは同じプロセスツリーに属するタブの音声をまとめて取り込みます。保存したソフトが終了している場合は起動してから開始します。同じ実行ファイルの候補が複数あり、対象を特定できない場合は一覧から選び直してください。`全体に戻す` で出力デバイス単位の字幕に戻せます。ソフト単位の取り込みには [Windows ビルド 20348 以降](https://learn.microsoft.com/en-us/samples/microsoft/windows-classic-samples/applicationloopbackaudio-sample/) が必要です。

デスクトップ全体の場合は、同じデバイスで同時に再生している音声が混ざります。共有モードの再生音を対象とします。認識と翻訳は [WhisperCaption](https://github.com/nanaka5437/WhisperCaption) のコードをベースにしています。

## 字幕の翻訳

1. `設定…` の「翻訳」で翻訳先（日本語なら `ja`）、ポート、サーバーで使うモデル名を指定します。`形式` は、一般的なチャットモデルなら `汎用（指示文）`、TranslateGemma の GGUF なら `TranslateGemma`、PLaMo 3 Translate の GGUF なら `PLaMo 3 Translate` を選びます。
2. 既に `llama-server` を起動している場合は、実行ファイル欄を空にします。アプリから起動する場合は `llama-server.exe` と GGUF モデルを選びます。既定の引数には TranslateGemma と PLaMo 3 Translate に必要な `--jinja` が含まれます。TVTest 版などと別々のサーバーを起動する場合は、それぞれ異なるポートを指定します。
3. 英語音声を日本語にする場合は認識言語を `英語` に設定し、`字幕を翻訳` をオンにします。`原文も表示する` は翻訳設定から選べます。翻訳のオン・オフは認識中も切り替えられます。翻訳先や接続先を変更するときは先に認識を停止します。

確定した字幕テキストを `127.0.0.1` の OpenAI 互換 API に送り、翻訳が得られない場合やサーバーの起動中は原文を表示します。自動起動のログは `%TEMP%\WhisperCaption-WASAPI-llama-server.log` に出力します。

### PLaMo 3 Translate を使う

Preferred Networks の [PLaMo 3 Translate 0.8B](https://huggingface.co/pfnet/plamo-3-translate-0.8b-GGUF) は、TranslateGemma 4B の 5 分の 1 ほどの大きさの翻訳専用モデルです。派生元の WhisperCaption での計測では、CPU だけで 1 字幕を約 0.25 秒で翻訳しました（TranslateGemma 4B は約 2 秒）。日本語・英語を含む 53 言語に対応します。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\setup.ps1 -Destination .\out -Translation -TranslationModel plamo
```

`形式` で `PLaMo 3 Translate` を選ぶか、INI の `[Translation]` に `TranslationFormat="plamo"` を書きます。原文はそのまま送り、言語は `chat_template_kwargs` の `source_lang` と `target_lang` で渡します。認識言語が `自動検出` の場合は検出した言語を渡し、分からない場合は PLaMo が判定します。以前の `TranslateGemma="1"` は `TranslationFormat="translategemma"` として読み込み、設定を保存すると置き換わります。

PLaMo 3 Translate は [PLaMo Community License](https://plamo.preferredai.jp/info/plamo-community-license-en) の下で提供されています。個人利用などの非商用利用は登録なしで無料ですが、商用利用には条件があります。

## 字幕ログ

「字幕ログ…」で別ウィンドウを開きます。上部に認識状態、中央に時刻付きの確定字幕、下部に認識途中の文字を表示します。履歴は選択してコピーできます。末尾を表示中は自動でスクロールします。字幕表示と翻訳の切り替え、一時停止と再開、履歴のクリアができます。

ログを閉じても履歴は残ります。停止後も「保存…」からテキスト（TXT）、SubRip（SRT）、WebVTT（VTT）で保存できます。次の認識開始、クリア、アプリ終了で履歴は消えます。自動保存はしません。

## テーマ

「設定…」の「テーマ」で「Windows に合わせる」（初期値）、「ライト」、「ダーク」を選択し、OK で反映します。メイン画面、設定画面、ソフト選択画面、字幕ログに適用し、字幕の配色は維持します。INI の `[Appearance]` に `Theme`（`system` / `light` / `dark`）を保存します。

[win32-darkmodelib](https://github.com/ozone10/win32-darkmodelib/tree/e8ec95ba631462f01e238e63f7d06c1e6829a7a1) を静的リンクしています。ソースとライセンス（MPL-2.0、一部 MIT など）は `third_party/darkmodelib` にあります。

## 設定ファイル

`設定…` から、音声認識モデル、認識言語、GPU、出力デバイスまたは対象ソフト、翻訳の設定を編集できます。`OK` で起動した実行ファイルと同じフォルダーに、拡張子だけを `.ini` に変えた名前でまとめて保存します。`WhisperCaption-WASAPI.exe` は `WhisperCaption-WASAPI.ini`、`字幕.TV.exe` は `字幕.TV.ini` を読み書きします。改名後も設定を引き継ぐには、INI ファイルも同じ名前に変更してください。メイン画面での変更も同じファイルに保存されます。対象ソフトは実行ファイルのパスとウィンドウ名で記録します。

`[Recognition]` の `Model`、`VadModel`（Parakeet 用の Silero VAD。既定は `silero-vad-309K-v6.2-F32.gguf`）と `[Translation]` の `Server`、`ServerModel` は、絶対パスと起動した EXE のフォルダーを基準とする相対パスに対応します。例として `models\speech.bin` や `..\models\translation.gguf` を指定できます。「参照…」で EXE と同じフォルダーかその配下のファイルを選ぶと相対パスで保存します。手入力したパスはそのまま保存します。例えば `Server="llama.cpp\llama-server.exe"` で自動起動できます。`Server` が空欄の場合は起動済みのサーバーに接続します。

旧版の `translation.ini` は、新しい設定ファイルがないときに読み継ぎます。CPU 版と CUDA 版を別フォルダーに置いた場合は、それぞれのフォルダーに設定が保存されます。
