#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <mutex>
#include "Engine.h"
#include "Recognizer.h"
#include "AudioGain.h"
#include "CaptionTiming.h"
#include "SpeechCheck.h"
#include "Text.h"
#include "whisper.h"
#include "ggml-backend.h"

namespace {
static_assert(WHISPER_SAMPLE_RATE == Engine::SampleRate);
constexpr int SampleRate = Engine::SampleRate;
constexpr size_t KeepSamples = SampleRate / 5;  // Overlap kept between windows (200 ms)
constexpr size_t TailSamples = SampleRate * 7 / 10; // Trailing silence that ends an utterance

// Measured with large-v3-turbo on Japanese speech with recorded pauses. Average
// log probability of the tokens: about -0.1 for speech, -0.5 for made-up text.
constexpr float PauseVoice = 0.1f;     // Fewer seconds of voice in a window are a pause.
constexpr float PauseLogProb = -0.2f;  // Text in a pause has to be this sure.
constexpr size_t MissedTokens = 10;    // When text this long shrinks to less than half as the
constexpr float MissedLogProb = -0.1f; // window grows, and is less sure than this, it is wrong.

float Rms(const float *begin, const float *end)
{
	if (begin == end)
		return 0;
	double sum = 0;
	for (auto p = begin; p != end; ++p)
		sum += double(*p) * *p;
	return static_cast<float>(std::sqrt(sum / (end - begin)));
}

void Log(ggml_log_level level, const char *text, void *)
{
	if (level >= GGML_LOG_LEVEL_WARN)
		OutputDebugStringA(text);
}

// Ends a repetition loop while decoding: the token that would start the next
// round is not allowed, and Whisper goes on with the speech or stops. Without
// this it repeats the words until the token limit and loses what follows.
void EndLoop(whisper_context *, whisper_state *, const whisper_token_data *tokens, int count,
	float *logits, void *)
{
	constexpr int longest = static_cast<int>(SpeechCheck::LoopUnit * SpeechCheck::LoopTimes);
	std::vector<int> ids;
	for (int i = std::max(0, count - longest); i < count; ++i)
		ids.push_back(tokens[i].id);
	if (const size_t unit = SpeechCheck::LoopAtEnd(ids))
		logits[ids[ids.size() - unit]] = -INFINITY;
}

// Loads whisper.dll, ggml.dll and the ggml backends from the plugin's folder.
// The backends (ggml-cpu-*.dll, ggml-cuda.dll, ggml-vulkan.dll) are loaded at run time, so
// a GPU backend whose runtime is missing is just skipped and the CPU is used.
// ggml-cuda.dll needs cudart/cublas, found in the folder itself or in the CUDA
// Toolkit (CUDA_PATH, CUDA_PATH_Vxx_y). ggml loads the backends with plain
// LoadLibraryW, which does not search those folders, so load them here first
// while the folders are added; ggml then gets the modules already loaded.
bool LoadWhisper(const std::wstring &directory)
{
	static std::mutex s_loadMutex;
	static bool s_loaded = false;
	static std::wstring s_loadedDirectory;
	std::lock_guard lock(s_loadMutex);
	if (s_loaded && _wcsicmp(s_loadedDirectory.c_str(), directory.c_str()) == 0)
		return true;

	std::vector<DLL_DIRECTORY_COOKIE> cookies;
	auto add = [&](std::wstring dir) {
		for (auto sub : {L"\\bin", L"\\bin\\x64"}) {
			const auto bin = dir + sub;
			const DWORD attributes = GetFileAttributesW(bin.c_str());
			if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY))
				continue;
			if (auto cookie = AddDllDirectory(bin.c_str()))
				cookies.push_back(cookie);
		}
	};
	if (auto env = GetEnvironmentStringsW()) {
		for (auto p = env; *p; p += wcslen(p) + 1) {
			const std::wstring entry(p);
			const auto eq = entry.find(L'=');
			if (eq != std::wstring::npos && _wcsnicmp(entry.c_str(), L"CUDA_PATH", 9) == 0)
				add(entry.substr(eq + 1));
		}
		FreeEnvironmentStringsW(env);
	}
	constexpr DWORD flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
	DWORD mode = 0;
	SetThreadErrorMode(SEM_FAILCRITICALERRORS, &mode); // No dialog for a missing CUDA DLL or Vulkan driver
	HMODULE whisperModule = LoadLibraryExW((directory + L"\\whisper.dll").c_str(), nullptr, flags);
	bool ok = whisperModule != nullptr;
	std::vector<HMODULE> preloaded;
	WIN32_FIND_DATAW found;
	HANDLE find = ok ? FindFirstFileW((directory + L"\\ggml-*.dll").c_str(), &found) : INVALID_HANDLE_VALUE;
	if (find != INVALID_HANDLE_VALUE) {
		do {
			const std::wstring name(found.cFileName);
			// Skip ggml-base.dll (loaded with whisper.dll) and ggml-cpu-*.dll (ggml selects one variant).
			if (_wcsicmp(name.c_str(), L"ggml-base.dll") == 0
					|| _wcsnicmp(name.c_str(), L"ggml-cpu", 8) == 0)
				continue;
			if (HMODULE module = LoadLibraryExW((directory + L"\\" + name).c_str(), nullptr, flags))
				preloaded.push_back(module); // Failure is skipped so missing GPU runtimes fall back to CPU.
		} while (FindNextFileW(find, &found));
		FindClose(find);
	}
	if (ok) {
		ggml_backend_load_all_from_path(Narrow(directory).c_str()); // UTF-8
		ok = ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_CPU) != nullptr;
	}
	// Release temporary preload references; ggml holds its own references to adopted backends.
	for (HMODULE module : preloaded)
		FreeLibrary(module);
	for (auto cookie : cookies)
		RemoveDllDirectory(cookie);
	if (!ok && whisperModule)
		FreeLibrary(whisperModule);
	SetThreadErrorMode(mode, nullptr);
	if (ok) {
		s_loaded = true;
		s_loadedDirectory = directory;
	}
	return ok;
}

// Recognizes a window that grows by Step() samples: the text so far is the
// partial text, and the window is committed at a pause in speech, when it
// reaches LengthMs, or before a gap in the audio. Its last 200 ms start the
// next window, so the first caption of a window may repeat the last one, and
// is then dropped. Quiet audio is raised by automatic gain before inference.
// Text that Whisper made up is dropped, and loops are said once.
class WhisperEngine final : public Engine {
public:
	~WhisperEngine() override
	{
		if (m_Context)
			whisper_free(m_Context);
	}

	bool Load(const RecognizerSettings &settings, const std::function<void(const std::wstring &)> &status) override
	{
		m_Settings = settings;
		// speech.cpp's ggml.dll and whisper.cpp's have the same names: a process
		// can hold only one of them.
		if (GetModuleHandleW(L"speech.dll")) {
			status(L"Whisper のモデルに切り替えるにはアプリを再起動してください（Parakeet を読み込み済み）");
			return false;
		}
		// whisper.dll and ggml.dll are delay-loaded. Load them from the app's
		// own folder so that their dependencies resolve there too.
		if (!LoadWhisper(settings.Directory)) {
			status(L"whisper.dll を読み込めません: " + settings.Directory + L"\\whisper.dll");
			return false;
		}
		if (GetFileAttributesW(settings.Model.c_str()) == INVALID_FILE_ATTRIBUTES) {
			status(L"モデルがありません: " + settings.Model);
			return false;
		}
		status(L"モデル読み込み中");
		whisper_log_set(Log, nullptr);
		auto params = whisper_context_default_params();
		params.use_gpu = settings.Gpu;
		m_Context = whisper_init_from_file_with_params(Narrow(settings.Model).c_str(), params);
		if (!m_Context) {
			status(L"モデルを読み込めません: " + settings.Model);
			return false;
		}
		// whisper.cpp uses the first GPU when asked to and one is available.
		m_Gpu = settings.Gpu && (ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_GPU)
			|| ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_IGPU));

		m_Step = size_t(std::max(500, settings.StepMs)) * SampleRate / 1000;
		m_Length = std::max(m_Step * 2, size_t(std::max(2000, settings.LengthMs)) * SampleRate / 1000);

		m_Params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
		m_Params.n_threads = std::max(1, settings.Threads);
		m_Params.language = m_Settings.Language.c_str();
		m_Params.translate = false;
		m_Params.no_context = true;       // Conditioning on earlier text tends to loop.
		m_Params.print_progress = false;
		m_Params.print_realtime = false;
		m_Params.print_special = false;
		m_Params.print_timestamps = false;
		m_Params.suppress_blank = true;
		m_Params.suppress_nst = true;     // No "(音楽)" style non-speech tokens
		m_Params.temperature_inc = 0.0f;  // No fallback decoding. Faster, fewer hallucinations.
		m_Params.no_speech_thold = 0.6f;
		m_Params.logits_filter_callback = EndLoop;
		return true;
	}

	bool Gpu() const override { return m_Gpu; }
	size_t Step() const override { return m_Step; }

	void Restart(long long position) override
	{
		m_Window.clear();
		m_Kept = 0;
		m_Heard = {};
		m_Start = position;
		m_Last.clear();
	}

	Output Process(const float *audio, size_t count, const Context &context) override
	{
		m_Window.insert(m_Window.end(), audio, audio + count);
		Output output;

		// Skip inference when the whole window is silent.
		const float level = Rms(m_Window.data(), m_Window.data() + m_Window.size());
		if (level < m_Settings.SilenceLevel) {
			KeepTail(KeepSamples);
			m_Last.clear(); // The old overlap was replaced by silence.
			output.Kind = Output::Silence;
			return output;
		}

		// Commit at a pause in speech or when the window gets too long.
		const auto quiet = [&](size_t samples) {
			return m_Window.size() > samples && Rms(m_Window.data() + m_Window.size() - samples,
				m_Window.data() + m_Window.size()) < std::max(m_Settings.SilenceLevel, level * 0.35f);
		};
		const bool translating = context.Translating;
		// At short intervals, allow one more inference when a hard cut would
		// leave a fraction of a spoken word in the next window.
		const bool grace = translating && m_Step <= SampleRate
			&& m_Window.size() < m_Length + m_Step && !quiet(TailSamples);
		const bool limit = m_Window.size() >= m_Length && !grace;
		// With frequent inference a short pause inside a sentence can land
		// exactly on the end of a window. Give it a little more context.
		const size_t pause = translating && m_Step < SampleRate ? SampleRate * 95 / 100 : TailSamples;
		// Before a gap, commit what was heard: the window is reset next.
		bool commit = context.Flush || limit || (m_Window.size() >= m_Step * 2 && quiet(pause));

		m_Params.abort_callback = context.Abort;
		m_Params.abort_callback_user_data = context.AbortData;
		const auto &input = AudioGain::Apply(m_Window, level, m_Boosted);
		if (whisper_full(m_Context, m_Params, input.data(), static_cast<int>(input.size())) != 0) {
			// Aborted by Stop() or Reset(): the loop starts over. Otherwise drop
			// this window so that a failure does not let it grow without limit.
			if (!context.Aborted())
				KeepTail(KeepSamples);
			return output;
		}
		auto heard = Read(SpeechCheck::VoicedSeconds(m_Window.data() + m_Kept, m_Window.size() - m_Kept,
			m_Settings.SilenceLevel / 2, PauseVoice) >= PauseVoice);
		// Sometimes a stock phrase replaces the speech of a whole window. Then use
		// the text from before it grew, and leave the newer audio to the next window.
		if (Missed(heard)) {
			heard = m_Heard;
		} else {
			heard.Samples = m_Window.size();
			m_Heard = heard;
		}
		auto &segments = heard.Segments;

		if (translating && commit && !limit && !context.Flush && !segments.empty()
				&& !CaptionTiming::SentenceEnd(segments.back().Text) && !quiet(SampleRate * 11 / 10))
			commit = false;

		if (!commit) {
			output.Kind = Output::Partial;
			output.Text = std::move(heard.Text);
			return output;
		}

		// Use the language of this window, including when Language=auto.
		if (context.Language) {
			if (const auto code = whisper_lang_str(whisper_full_lang_id(m_Context)))
				output.Language = Widen(code);
		}
		auto previous = std::move(m_Last);
		m_Last.clear();
		// Deduplicate the leading overlap segment before merging segments for translation.
		size_t begin = 0;
		if (!segments.empty() && CaptionTiming::Replayed(
				previous, segments.front().Text, true, segments.front().Start - m_Start, KeepSamples))
			begin = 1;
		for (size_t i = begin; i < segments.size(); ++i) {
			auto &segment = segments[i];
			m_Last = segment.Text;
			// A Whisper segment may end mid-sentence. Translate the whole phrase
			// with the first start time and the maximum end time.
			if (translating && !output.Cues.empty() && !CaptionTiming::SentenceEnd(output.Cues.back().Text)) {
				auto &cue = output.Cues.back();
				if (cue.Text.back() < 128 && segment.Text.front() < 128)
					cue.Text += L' ';
				cue.Text += segment.Text;
				cue.End = std::max(cue.End, segment.End);
			} else {
				output.Cues.push_back(std::move(segment));
			}
		}
		output.Kind = Output::Final;
		KeepTail(m_Window.size() - heard.Samples + KeepSamples);
		return output;
	}

private:
	struct Heard {
		std::vector<Cue> Segments;
		std::wstring Text;
		size_t Samples = 0; // Length of the window it was heard in
		size_t Tokens = 0;  // Without loops
		float LogProb = 0;  // Average of the tokens
	};

	// What whisper_full() recognized in the window. Without speech, text is
	// kept only when Whisper is sure of it: whispering has no voice either.
	Heard Read(bool speech) const
	{
		Heard heard;
		double total = 0;
		size_t count = 0;
		const long long windowSamples = static_cast<long long>(m_Window.size());
		const int segmentCount = whisper_full_n_segments(m_Context);
		for (int i = 0; i < segmentCount; ++i) {
			if (whisper_full_get_segment_no_speech_prob(m_Context, i) > m_Params.no_speech_thold)
				continue;
			std::vector<int> tokens;
			double sum = 0;
			for (int k = 0; k < whisper_full_n_tokens(m_Context, i); ++k) {
				const auto token = whisper_full_get_token_data(m_Context, i, k);
				if (token.id >= whisper_token_eot(m_Context))
					continue; // Timestamps and other special tokens
				tokens.push_back(token.id);
				sum += token.plog;
			}
			if (!speech && sum < PauseLogProb * tokens.size())
				continue;
			std::string raw = whisper_full_get_segment_text(m_Context, i);
			const auto keep = SpeechCheck::WithoutLoops(tokens);
			if (keep.size() < tokens.size()) {
				raw.clear();
				for (size_t k : keep)
					raw += whisper_token_to_str(m_Context, tokens[k]);
			}
			auto segment = Trim(Widen(raw.c_str()));
			if (segment.empty())
				continue;
			heard.Tokens += keep.size();
			count += tokens.size();
			total += sum;
			// Timestamps are in 10 ms units. Clamp inside the current window so
			// out-of-range or negative Whisper timestamps cannot break formatting.
			const long long offset0 = std::clamp(
				whisper_full_get_segment_t0(m_Context, i) * SampleRate / 100, 0LL, windowSamples);
			const long long offset1 = std::clamp(
				whisper_full_get_segment_t1(m_Context, i) * SampleRate / 100, offset0, windowSamples);
			if (!heard.Text.empty() && heard.Text.back() < 128 && segment.front() < 128)
				heard.Text += L' ';
			heard.Text += segment;
			heard.Segments.push_back({m_Start + offset0, m_Start + offset1, std::move(segment)});
		}
		if (count)
			heard.LogProb = static_cast<float>(total / count);
		return heard;
	}

	// Whether the speech in m_Heard is gone from what was heard after the window grew.
	bool Missed(const Heard &heard) const
	{
		return m_Heard.Tokens >= MissedTokens && heard.Tokens * 2 < m_Heard.Tokens
			&& (!heard.Tokens || heard.LogProb < MissedLogProb);
	}

	// Drops all but the last keep samples of the window.
	void KeepTail(size_t keep)
	{
		if (m_Window.size() > keep) {
			m_Start += static_cast<long long>(m_Window.size() - keep);
			m_Window.erase(m_Window.begin(), m_Window.end() - keep);
		}
		m_Kept = std::min(m_Window.size(), KeepSamples);
		m_Heard = {};
	}

	RecognizerSettings m_Settings; // m_Params.language points into it.
	whisper_context *m_Context = nullptr;
	whisper_full_params m_Params{};
	bool m_Gpu = false;
	size_t m_Step = 0, m_Length = 0;
	std::vector<float> m_Window;  // 16 kHz mono, the audio being recognized
	size_t m_Kept = 0;            // Samples at its start that the last window had too
	Heard m_Heard;                // The last good text of the window as it grew
	std::vector<float> m_Boosted; // m_Window after automatic gain
	long long m_Start = 0;        // Position of m_Window[0] since the session started
	std::wstring m_Last;          // The last caption committed, which the next window may repeat
};
}

std::unique_ptr<Engine> CreateWhisperEngine()
{
	return std::make_unique<WhisperEngine>();
}
