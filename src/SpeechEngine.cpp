#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>
#include "Engine.h"
#include "Recognizer.h"
#include "Text.h"
#include "speech.h"

namespace {
constexpr int SampleRate = Engine::SampleRate;
constexpr int ApiMajor = 4; // speech.cpp's C API that this file is written for
// Audio kept before a region can start: its padding and the detection's delay.
constexpr long long LeadSamples = SampleRate;
// The most audio kept, whatever the detection says.
constexpr long long MaxSamples = SampleRate * 60;
// Parakeet writes words for music, songs and sound effects too. Silero VAD
// finds speech in them with a probability above the threshold of 0.5, but
// seldom above 0.7, which speech passes: a region is recognized only when a
// second detection with that threshold finds MinStrictSamples of speech in it.
// It loses some short interjections, such as "はあ" or "どうぞ".
constexpr double StrictThreshold = 0.7;
constexpr long long MinStrictSamples = SampleRate / 10;

void Log(speech_log_level level, const char *text, void *)
{
	if (level >= SPEECH_LOG_WARN)
		OutputDebugStringA(text);
}

// Whether text has a letter or a digit: Parakeet can write a lone "?".
bool Wordy(const std::wstring &text)
{
	std::vector<WORD> types(text.size());
	if (text.empty() || !GetStringTypeW(CT_CTYPE1, text.c_str(), static_cast<int>(text.size()), types.data()))
		return false;
	return std::any_of(types.begin(), types.end(), [](WORD type) { return (type & (C1_ALPHA | C1_DIGIT)) != 0; });
}

std::wstring LastError()
{
	const char *error = speech_last_error();
	return error ? Widen(error) : std::wstring();
}

long long Samples(double seconds)
{
	return std::llround(seconds * SampleRate);
}

// speech.dll is delay-loaded. Load it from its own folder, so that it gets
// the ggml*.dll there, which differ from whisper.cpp's. speech.dll loads its
// ggml backends from its own folder.
bool LoadSpeech(const std::wstring &directory)
{
	constexpr DWORD flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
	DWORD mode = 0;
	SetThreadErrorMode(SEM_FAILCRITICALERRORS, &mode); // No dialog for a missing Vulkan driver
	const bool ok = LoadLibraryExW((directory + L"\\speech.dll").c_str(), nullptr, flags) != nullptr;
	SetThreadErrorMode(mode, nullptr);
	return ok;
}

// A speech.cpp recognition model, such as Parakeet, given one utterance at a
// time: Silero VAD finds the regions where someone speaks as the audio
// arrives, and each region is recognized whole once it has ended. Parakeet
// drops whole sentences from audio that holds several, so it must not get
// longer stretches.
class SpeechEngine final : public Engine {
public:
	~SpeechEngine() override
	{
		// Without speech.dll, calling it would raise the delay-load exception.
		if (!m_Loaded)
			return;
		if (m_Detection)
			speech_detection_free(m_Detection);
		if (m_StrictDetection)
			speech_detection_free(m_StrictDetection);
		if (m_Regions)
			speech_request_free(m_Regions);
		if (m_Strict)
			speech_request_free(m_Strict);
		if (m_Vad)
			speech_model_free(m_Vad);
		if (m_Model)
			speech_model_free(m_Model);
	}

	bool Load(const RecognizerSettings &settings, const std::function<void(const std::wstring &)> &status) override
	{
		// speech.cpp's ggml.dll and whisper.cpp's have the same names: a process
		// can hold only one of them.
		if (GetModuleHandleW(L"whisper.dll")) {
			status(L"Parakeet に切り替えるにはアプリを再起動してください（Whisper を読み込み済み）");
			return false;
		}
		// Before loading speech.dll, after which Whisper would need a restart.
		for (auto path : {&settings.Model, &settings.VadModel}) {
			if (GetFileAttributesW(path->c_str()) == INVALID_FILE_ATTRIBUTES) {
				status(L"モデルがありません: " + *path);
				return false;
			}
		}
		const auto directory = settings.Directory + L"\\speech";
		if (!LoadSpeech(directory)) {
			status(L"speech.dll を読み込めません: " + directory + L"\\speech.dll");
			return false;
		}
		if (speech_api_version_major() != ApiMajor) {
			status(L"speech.dll の版が合いません: " + Widen(speech_version()));
			return false;
		}
		m_Loaded = true;
		status(L"モデル読み込み中");
		speech_log_set(Log, nullptr);

		speech_load_params *params = nullptr;
		if (speech_load_params_new(&params) != SPEECH_OK) {
			status(L"モデルを読み込めません: " + LastError());
			return false;
		}
		// "auto": the first GPU or integrated GPU, or the CPU without one.
		bool ok = speech_load_params_set_device(params, settings.Gpu ? "auto" : "cpu") == SPEECH_OK
			&& speech_load_params_set_threads(params, std::max(1, settings.Threads)) == SPEECH_OK
			&& speech_model_load(Narrow(settings.Model).c_str(), params, &m_Model) == SPEECH_OK;
		if (!ok) {
			status(L"モデルを読み込めません: " + settings.Model + L"（" + LastError() + L"）");
			speech_load_params_free(params);
			return false;
		}
		// The VAD runs on the CPU with one thread, as speech.cpp's own --vad does.
		ok = speech_load_params_set_device(params, "cpu") == SPEECH_OK
			&& speech_load_params_set_threads(params, 1) == SPEECH_OK
			&& speech_model_load(Narrow(settings.VadModel).c_str(), params, &m_Vad) == SPEECH_OK;
		speech_load_params_free(params);
		if (!ok) {
			status(L"VAD のモデルを読み込めません: " + settings.VadModel + L"（" + LastError() + L"）");
			return false;
		}

		speech_model_info *info = nullptr;
		if (speech_model_get_info(m_Model, &info) == SPEECH_OK) {
			const char *device = speech_model_info_device(info);
			for (size_t i = 0; device && i < speech_device_count(); ++i) {
				const char *name = speech_device_name(i);
				speech_device_kind kind;
				if (name && !_stricmp(name, device) && speech_device_get_kind(i, &kind) == SPEECH_OK)
					m_Gpu = kind != SPEECH_DEVICE_CPU;
			}
			// A Parakeet model recognizes one language and does not say which it heard.
			if (speech_model_info_language_count(info) == 1)
				m_Language = Widen(speech_model_info_language(info, 0));
			speech_model_info_free(info);
		}

		// The detection's options, as speech.cpp's own --vad sets them (OpenAI's
		// server_vad), and LengthMs for the longest region.
		speech_option timestamps{}, threshold{}, pad{}, silence{}, longest{};
		ok = speech_option_from_name("timestamps", &timestamps) == SPEECH_OK
			&& speech_option_from_name("threshold", &threshold) == SPEECH_OK
			&& speech_option_from_name("speech_pad_ms", &pad) == SPEECH_OK
			&& speech_option_from_name("min_silence_duration_ms", &silence) == SPEECH_OK
			&& speech_option_from_name("max_speech_duration_s", &longest) == SPEECH_OK
			&& speech_request_new(m_Vad, &m_Regions) == SPEECH_OK
			&& speech_request_set_float(m_Regions, threshold, 0.5) == SPEECH_OK
			&& speech_request_set_int(m_Regions, pad, 300) == SPEECH_OK
			&& speech_request_set_int(m_Regions, silence, 500) == SPEECH_OK
			&& speech_request_set_float(m_Regions, longest, std::max(2000, settings.LengthMs) / 1000.0) == SPEECH_OK
			// The second detection: no padding, and no gap of silence in its speech.
			&& speech_request_new(m_Vad, &m_Strict) == SPEECH_OK
			&& speech_request_set_float(m_Strict, threshold, StrictThreshold) == SPEECH_OK
			&& speech_request_set_int(m_Strict, pad, 0) == SPEECH_OK
			&& speech_request_set_int(m_Strict, silence, 100) == SPEECH_OK;
		m_Timestamps = timestamps;
		if (!ok || !Start(0)) {
			status(L"VAD を開始できません: " + LastError());
			return false;
		}
		return true;
	}

	bool Gpu() const override { return m_Gpu; }
	// The detection gives a region once 500 ms of silence has ended it.
	size_t Step() const override { return SampleRate / 5; }

	void Restart(long long position) override
	{
		Start(position);
	}

	Output Process(const float *audio, size_t count, const Context &context) override
	{
		Output output;
		// Starting the detections failed before: try again from this audio on.
		if ((!m_Detection || !m_StrictDetection) && !Start(m_AudioStart)) {
			m_AudioStart += static_cast<long long>(count);
			return output;
		}
		m_Audio.insert(m_Audio.end(), audio, audio + count);
		if (speech_detection_push(m_Detection, audio, count) != SPEECH_OK
				|| speech_detection_push(m_StrictDetection, audio, count) != SPEECH_OK) {
			// A detection that failed takes no more audio: start another one.
			Start(m_AudioStart + static_cast<long long>(m_Audio.size()));
			return output;
		}

		for (const size_t regions = speech_detection_region_count(m_StrictDetection); m_NextStrict < regions; ++m_NextStrict) {
			double start, end;
			if (speech_detection_region(m_StrictDetection, m_NextStrict, &start, &end) == SPEECH_OK)
				m_Speech.push_back({m_Origin + Samples(start), m_Origin + Samples(end)});
		}
		for (const size_t regions = speech_detection_region_count(m_Detection); m_Next < regions; ++m_Next) {
			double start, end;
			if (speech_detection_region(m_Detection, m_Next, &start, &end) != SPEECH_OK)
				continue;
			const long long first = m_Origin + Samples(start), last = m_Origin + Samples(end);
			if (Speech(first, last) < MinStrictSamples)
				continue; // Music or noise
			if (!Recognize(first, last, context, output.Cues))
				return {}; // Aborted: the Recognizer restarts the engine.
		}
		// Before a gap the region under way ends with the audio: recognize it
		// now, as Restart() follows and drops it.
		if (double start; context.Flush && speech_detection_speaking(m_Detection, &start, nullptr)) {
			const long long first = m_Origin + Samples(start);
			const long long last = m_AudioStart + static_cast<long long>(m_Audio.size());
			if (Speech(first, last) >= MinStrictSamples && !Recognize(first, last, context, output.Cues))
				return {};
		}

		// Keep the audio of the region under way, or enough for one to start.
		const long long end = m_AudioStart + static_cast<long long>(m_Audio.size());
		long long keep = end - LeadSamples;
		double start;
		if (speech_detection_speaking(m_Detection, &start, nullptr))
			keep = std::min(keep, m_Origin + Samples(start));
		Drop(std::max(keep, end - MaxSamples));
		std::erase_if(m_Speech, [this](const auto &speech) { return speech.second <= m_AudioStart; });

		if (!output.Cues.empty()) {
			output.Kind = Output::Final;
			if (context.Language)
				output.Language = m_Language;
		}
		return output;
	}

private:
	// Starts new detections whose audio begins at position.
	bool Start(long long position)
	{
		speech_detection_free(m_Detection);
		speech_detection_free(m_StrictDetection);
		m_Detection = m_StrictDetection = nullptr;
		m_Origin = m_AudioStart = position;
		m_Audio.clear();
		m_Speech.clear();
		m_Next = m_NextStrict = 0;
		if (speech_detection_start(m_Regions, SampleRate, &m_Detection) != SPEECH_OK
				|| speech_detection_start(m_Strict, SampleRate, &m_StrictDetection) != SPEECH_OK) {
			if (m_Detection)
				speech_detection_free(m_Detection);
			if (m_StrictDetection)
				speech_detection_free(m_StrictDetection);
			m_Detection = m_StrictDetection = nullptr;
			return false;
		}
		return true;
	}

	// The samples from first to last that the second detection finds speech in,
	// the speech under way included.
	long long Speech(long long first, long long last) const
	{
		long long total = 0;
		auto add = [&](long long start, long long end) {
			total += std::max(0LL, std::min(last, end) - std::max(first, start));
		};
		for (const auto &[start, end] : m_Speech)
			add(start, end);
		double start;
		if (speech_detection_speaking(m_StrictDetection, &start, nullptr))
			add(m_Origin + Samples(start), m_AudioStart + static_cast<long long>(m_Audio.size()));
		return total;
	}

	// Drops the audio before position.
	void Drop(long long position)
	{
		if (position <= m_AudioStart)
			return;
		const auto count = static_cast<size_t>(std::min<long long>(position - m_AudioStart, m_Audio.size()));
		m_Audio.erase(m_Audio.begin(), m_Audio.begin() + count);
		m_AudioStart += static_cast<long long>(count);
	}

	static int Progress(double, void *data)
	{
		return static_cast<const Context *>(data)->Aborted() ? 1 : 0;
	}

	// Recognizes the audio from first to last and adds its sentences to cues.
	// False when it was aborted. A failure only loses this region.
	bool Recognize(long long first, long long last, const Context &context, std::vector<Cue> &cues)
	{
		first = std::max(first, m_AudioStart);
		last = std::min(last, m_AudioStart + static_cast<long long>(m_Audio.size()));
		if (last <= first)
			return true;
		speech_request *request = nullptr;
		if (speech_request_new(m_Model, &request) != SPEECH_OK)
			return true;
		speech_status result = speech_request_set_audio(request, m_Audio.data() + (first - m_AudioStart),
			static_cast<size_t>(last - first), SampleRate);
		if (result == SPEECH_OK)
			result = speech_request_set_bool(request, m_Timestamps, 1);
		if (result == SPEECH_OK)
			result = speech_request_set_progress(request, Progress, const_cast<Context *>(&context));
		if (result == SPEECH_OK)
			result = speech_transcribe(request);
		if (result == SPEECH_OK) {
			const auto *recognized = speech_request_result(request);
			// A segment ends where the model ends a sentence.
			const size_t segments = speech_result_segment_count(recognized);
			for (size_t i = 0; i < segments; ++i) {
				double start, end;
				const char *text = nullptr;
				if (speech_result_segment(recognized, i, &start, &end, &text) != SPEECH_OK || !text)
					continue;
				if (auto sentence = Trim(Widen(text)); Wordy(sentence)) {
					const long long duration = last - first;
					const long long offset0 = std::clamp(Samples(start), 0LL, duration);
					const long long offset1 = std::clamp(Samples(end), offset0, duration);
					cues.push_back({first + offset0, first + offset1, std::move(sentence)});
				}
			}
			// No times: the whole region is one caption.
			if (!segments) {
				if (auto all = Trim(Widen(speech_result_text(recognized))); Wordy(all))
					cues.push_back({first, last, std::move(all)});
			}
		}
		speech_request_free(request);
		return result != SPEECH_CANCELLED;
	}

	bool m_Loaded = false;      // speech.dll is loaded
	speech_model *m_Model = nullptr, *m_Vad = nullptr;
	speech_request *m_Regions = nullptr;      // The detection's options
	speech_request *m_Strict = nullptr;       // The second detection's
	speech_detection *m_Detection = nullptr, *m_StrictDetection = nullptr;
	speech_option m_Timestamps{};
	bool m_Gpu = false;
	std::wstring m_Language;
	long long m_Origin = 0;     // Position of the detection's first sample
	size_t m_Next = 0;          // The detection's next region to recognize
	size_t m_NextStrict = 0;    // The second detection's next region
	std::vector<std::pair<long long, long long>> m_Speech; // Its regions, as positions
	std::vector<float> m_Audio; // 16 kHz mono from m_AudioStart, for the regions
	long long m_AudioStart = 0;
};
}

std::unique_ptr<Engine> CreateSpeechEngine()
{
	return std::make_unique<SpeechEngine>();
}
