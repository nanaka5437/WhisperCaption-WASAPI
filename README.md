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

## 使い方

1. `参照…` でモデルの `.bin` を選択します。実行ファイルと同じ場所に `ggml-base.bin` があれば自動で入力されます。日本語や自動検出には多言語モデルを使ってください。
2. 出力デバイスと認識言語を選択し、`開始` を押します。字幕は操作ウィンドウのあるモニターの下部に出ます。字幕ウィンドウ上でのクリックは背後のアプリに届きます。
3. 出力先を変える場合は停止し、`更新` で一覧を読み直してから再開します。`Windows の既定の出力` は開始時に解決します。

特定のソフトの音声だけを取り込む場合は、認識を停止してから `ソフトを選択…` を押します。開いているウィンドウや音声セッションの一覧からソフトを選び、認識を開始します。対象は選択したプロセスとその子プロセスです。ブラウザーは同じプロセスツリーに属するタブの音声をまとめて取り込みます。対象のソフトを再起動した場合は一覧から選び直してください。`全体に戻す` で出力デバイス単位の字幕に戻せます。ソフト単位の取り込みには [Windows ビルド 20348 以降](https://learn.microsoft.com/en-us/samples/microsoft/windows-classic-samples/applicationloopbackaudio-sample/) が必要です。

デスクトップ全体の場合は、同じデバイスで同時に再生している音声が混ざります。共有モードの再生音を対象とします。認識処理は [WhisperCaption](https://github.com/nanaka5437/WhisperCaption) のコードをベースにしています。このアプリで操作できるのはライブ文字起こしと字幕表示です。
