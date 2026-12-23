#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <deque>
#include <string>
#include <thread>
#include <vector>
#include "AudioBuffer.h"

struct Transcript {
	struct Cue {
		// Start and End: "H:MM:SS.mmm" since the session started, for subtitles.
		// Clock: "HH:MM:SS", the local time when it was heard, for the history.
		std::wstring Start, End, Clock, Text;
	};
	std::wstring Partial, Status;
	std::vector<std::wstring> Captions; // Committed since the last Poll(), for the overlay
	bool Failed = false;
};

class TranslationServer; // Translator.cpp
class Engine;            // Engine.h

// How a caption is sent to llama-server.
enum class TranslationFormat {
	Generic,        // An instruction to translate, for a chat model
	TranslateGemma, // The caption, with TranslateGemma's source_lang_code and target_lang_code
	Plamo,          // The caption, with PLaMo 3 Translate's source_lang and target_lang
};

struct TranslationSettings {
	bool Enabled = false, Both = false;
	TranslationFormat Format = TranslationFormat::Generic;
	int MinimumMs = 1800;
	int Port = 8080;
	std::wstring Model = L"local", Target = L"ja";
	// Empty Server: connect to a llama-server that is already running.
	// Otherwise the plugin starts it with ServerModel and ServerArgs, and stops it.
	std::wstring Server, ServerModel, ServerArgs = L"-c 2048 -np 1 -ngl 99 --jinja";
	bool operator==(const TranslationSettings &) const = default;
};

struct RecognizerSettings {
	TranslationSettings Translation;
	std::wstring Directory;     // Folder containing whisper.dll and ggml*.dll
	std::wstring Model;         // Full path of the model file: *.bin whisper.cpp, *.gguf speech.cpp (Parakeet)
	std::wstring VadModel;      // Full path of the Silero VAD model for speech.cpp
	std::string Language = "ja";
	int Threads = 4;
	bool Gpu = true;
	int StepMs = 1500;          // Interval between inferences
	int LengthMs = 10000;       // Commit the window at this length at the latest
	// RMS below this (about -50 dBFS) is treated as silence. Quieter speech
	// above it is raised by automatic gain before inference.
	float SilenceLevel = 0.003f;
};

// Recognition runs on the worker thread with an Engine: whisper.cpp, or
// speech.cpp (Parakeet).
// The audio callback only takes the lock briefly to queue the audio.
class Recognizer {
public:
	~Recognizer();
	void Start(const RecognizerSettings &settings);
	void Reset();
	void Stop();
	// While paused, audio is dropped and the history is kept. Time stamps
	// after resuming include the paused time.
	void SetPaused(bool paused);
	// Starts or stops the translation (and the llama-server it started) as
	// settings.Enabled says, keeping the recognition and the history.
	// Captions waiting for translation are shown untranslated.
	void SetTranslation(const TranslationSettings &settings);
	void Push(const short *data, size_t frames, int channels);
	void NotifyDiscontinuity();
	bool Poll(Transcript &result, std::vector<Transcript::Cue> &added);

private:
	static constexpr wchar_t ServerStarting[] = L" / 翻訳サーバー起動中";
	static constexpr wchar_t ServerFailed[] = L" / 翻訳失敗（サーバー起動失敗・原文）";
	void StopTranslator();
	// Written under m_Mutex. m_Translating: committed captions go to m_Pending.
	// m_TranslatorStop: the translation thread is asked to end.
	std::atomic<bool> m_Translating{false}, m_TranslatorStop{false};
	void Translate(TranslationSettings settings);
	bool StartServer(const TranslationSettings &settings, TranslationServer &server, bool http);
	void Publish(Transcript::Cue cue, unsigned epoch);
	struct Pending {
		Transcript::Cue Cue;
		unsigned Epoch;
		std::wstring Language;
	};
	std::deque<Pending> m_Pending;
	std::condition_variable m_Queued;
	std::thread m_Translator;
	std::wstring m_TranslationStatus;
	void Run(RecognizerSettings settings);
	void Recognize(const RecognizerSettings &settings, Engine &engine);
	void SetStatus(const std::wstring &status, bool failed = false);
	std::wstring ActiveStatus() const { return m_Paused ? L"一時停止中" : L"認識中" + m_Device; }
	static bool Abort(void *data);

	std::mutex m_Mutex;
	std::condition_variable m_Changed;
	std::thread m_Worker;
	// Written under m_Mutex. Atomic so that the abort callback can read them lock-free.
	std::atomic<bool> m_Stop{true};
	std::atomic<unsigned> m_Generation{0};
	// Changed on pause and resume: the worker drops its window but keeps the session.
	std::atomic<unsigned> m_Epoch{0};
	bool m_Paused = false;
	bool m_Running = false;    // Recognizing, so the status shows 認識中 or 一時停止中
	std::wstring m_Device;     // " (GPU)" or " (CPU)", shown after 認識中
	unsigned long long m_PausedAt = 0; // GetTickCount64() when paused
	long long m_Skipped = 0;   // 16 kHz samples paused, not yet added to the session time
	unsigned long long m_PushedAt = 0; // FILETIME (UTC) when the last buffered sample arrived
	bool m_Dirty = false;
	Transcript m_Result;
	std::vector<Transcript::Cue> m_Published;

	// Ten seconds of mono 48 kHz PCM, so that a slow inference does not lose
	// audio. Drop oldest samples on overflow.
	AudioBuffer m_Buffer{48000 * 10};
};
