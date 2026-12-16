#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct RecognizerSettings; // Recognizer.h

// A speech recognizer that the Recognizer's worker thread drives. It gets the
// audio as it arrives, 16 kHz mono, and decides itself when to recognize it.
// Positions are 16 kHz samples since the session started.
// Only the worker thread calls it.
class Engine {
public:
	static constexpr int SampleRate = 16000;

	struct Cue {
		long long Start = 0, End = 0;
		std::wstring Text;
	};

	struct Output {
		enum Type {
			Nothing, // No result: waiting for more audio, failed or aborted
			Silence, // Only silence since the last call: the partial text ends
			Partial, // Text holds the text heard so far, which may change
			Final,   // Cues are committed, and the partial text ends
		} Kind = Nothing;
		std::vector<Cue> Cues;
		std::wstring Text;
		std::wstring Language; // With Final when Context::Language: the language heard, such as "ja"
	};

	struct Context {
		bool Translating = false; // The captions are translated: commit whole sentences
		bool Language = false;    // Give Output::Language with Final
		// The audio ends at a gap, and Restart() follows: commit what was heard.
		bool Flush = false;
		// Returns true when recognition should stop: Stop(), Reset() or a pause.
		bool (*Abort)(void *data) = nullptr;
		void *AbortData = nullptr;
		bool Aborted() const { return Abort && Abort(AbortData); }
	};

	virtual ~Engine() = default;
	// Loads the libraries and the model. Reports progress and errors through
	// status. False: the engine cannot be used, and the last status says why.
	virtual bool Load(const RecognizerSettings &settings, const std::function<void(const std::wstring &)> &status) = 0;
	// After Load(): whether recognition runs on a GPU.
	virtual bool Gpu() const = 0;
	// After Load(): how many samples to collect before each Process().
	virtual size_t Step() const = 0;
	// Drops the audio not yet committed. The next sample is at position.
	virtual void Restart(long long position) = 0;
	// Adds count samples and recognizes what it has when it is time to.
	virtual Output Process(const float *audio, size_t count, const Context &context) = 0;
};

// whisper.cpp, for a *.bin model.
std::unique_ptr<Engine> CreateWhisperEngine();
// speech.cpp (Parakeet) with Silero VAD, for a *.gguf model. Null when the
// app was built without speech.cpp.
#ifdef WHISPERCAPTION_SPEECH
std::unique_ptr<Engine> CreateSpeechEngine();
#else
inline std::unique_ptr<Engine> CreateSpeechEngine() { return nullptr; }
#endif
