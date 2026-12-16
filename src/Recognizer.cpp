#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include "Recognizer.h"
#include "AudioGain.h"
#include "CaptionTiming.h"
#include "whisper.h"
#include "ggml-backend.h"

namespace {
constexpr int SampleRate = WHISPER_SAMPLE_RATE; // 16 kHz
constexpr size_t KeepSamples = SampleRate / 5;  // Overlap kept between windows (200 ms)
constexpr size_t TailSamples = SampleRate * 7 / 10; // Trailing silence that ends an utterance

// Windowed sinc low-pass filter before decimation by three. Retain state
// across packets so packet boundaries do not introduce discontinuities.
class Decimator {
	static constexpr int Radius = 31;
	double m_Taps[2 * Radius + 1]{};
	short m_History[2 * Radius + 1]{};
	size_t m_Pos = 0;

public:
	Decimator()
	{
		constexpr double pi = 3.141592653589793;
		constexpr double cutoff = 6800.0 / 48000;
		double sum = 0;
		for (int i = -Radius; i <= Radius; ++i) {
			const double sinc = i ? sin(2 * pi * cutoff * i) / (pi * i) : 2 * cutoff;
			sum += m_Taps[i + Radius] = sinc * (0.54 + 0.46 * cos(pi * i / Radius));
		}
		for (auto &tap : m_Taps)
			tap /= sum;
	}

	float Convert(const short *samples)
	{
		for (int i = 0; i < 3; ++i) {
			m_History[m_Pos] = samples[i];
			m_Pos = (m_Pos + 1) % std::size(m_History);
		}
		size_t pos = m_Pos;
		double sum = 0;
		for (double tap : m_Taps) {
			sum += m_History[pos] * tap;
			pos = (pos + 1) % std::size(m_History);
		}
		return static_cast<float>(std::clamp(sum / 32768.0, -1.0, 1.0));
	}
};

float Rms(const float *begin, const float *end)
{
	if (begin == end)
		return 0;
	double sum = 0;
	for (auto p = begin; p != end; ++p)
		sum += double(*p) * *p;
	return static_cast<float>(std::sqrt(sum / (end - begin)));
}

std::wstring Widen(const char *utf8)
{
	const int length = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
	if (length <= 1)
		return {};
	std::wstring text(length - 1, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8, -1, text.data(), length);
	return text;
}

std::string Narrow(const std::wstring &text)
{
	const int length = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
	if (length <= 1)
		return {};
	std::string bytes(length - 1, '\0');
	WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, bytes.data(), length, nullptr, nullptr);
	return bytes;
}

std::wstring Trim(std::wstring text)
{
	for (auto &c : text)
		if (c < 32)
			c = L' ';
	const auto first = text.find_first_not_of(L' ');
	if (first == std::wstring::npos)
		return {};
	return text.substr(first, text.find_last_not_of(L' ') - first + 1);
}

// "HH:MM:SS" in local time, of a FILETIME in UTC.
std::wstring FormatClock(unsigned long long time)
{
	FILETIME utc{static_cast<DWORD>(time), static_cast<DWORD>(time >> 32)};
	SYSTEMTIME system, local;
	if (!FileTimeToSystemTime(&utc, &system) || !SystemTimeToTzSpecificLocalTime(nullptr, &system, &local))
		return L"--:--:--";
	wchar_t text[16];
	swprintf_s(text, L"%02u:%02u:%02u", local.wHour, local.wMinute, local.wSecond);
	return text;
}

unsigned long long Now()
{
	FILETIME now;
	GetSystemTimeAsFileTime(&now);
	return (static_cast<unsigned long long>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
}

// "H:MM:SS.mmm", the format SaveTranscript() expects.
std::wstring FormatTime(long long ms)
{
	wchar_t text[32];
	swprintf_s(text, L"%lld:%02lld:%02lld.%03lld", ms / 3600000, ms / 60000 % 60, ms / 1000 % 60, ms % 1000);
	return text;
}

void Log(ggml_log_level level, const char *text, void *)
{
	if (level >= GGML_LOG_LEVEL_WARN)
		OutputDebugStringA(text);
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

struct AbortState {
	const std::atomic<bool> *Stop;
	const std::atomic<unsigned> *Generation;
	unsigned Expected;
	const std::atomic<unsigned> *Epoch;
	unsigned ExpectedEpoch;
};
}

Recognizer::~Recognizer()
{
	Stop();
}

void Recognizer::Start(const RecognizerSettings &settings)
{
	Stop();
	{
		// Under the lock: the settings dialog restarts while audio arrives.
		std::lock_guard lock(m_Mutex);
		m_Stop = false;
		m_Result = {};
		m_Result.Status = L"準備中";
		m_Paused = false;
		m_Running = false;
		m_Translating = settings.Translation.Enabled;
		m_TranslatorStop = false;
	}
	Reset();
	try {
		if (settings.Translation.Enabled)
			m_Translator = std::thread(&Recognizer::Translate, this, settings.Translation);
		m_Worker = std::thread(&Recognizer::Run, this, settings);
	} catch (...) {
		Stop();
		throw;
	}
}

void Recognizer::SetTranslation(const TranslationSettings &settings)
{
	if (!settings.Enabled) {
		StopTranslator();
		return;
	}
	if (m_Translating)
		return;
	// A failed translator stops accepting work before its thread is joined.
	if (m_Translator.joinable())
		StopTranslator();
	{
		std::lock_guard lock(m_Mutex);
		if (m_Stop)
			return; // Not recognizing: Start() applies the setting.
		m_Translating = true;
		m_TranslatorStop = false;
		// At once, before the thread starts the server.
		if (!settings.Server.empty()) {
			m_TranslationStatus = ServerStarting;
			m_Dirty = true;
		}
	}
	try {
		m_Translator = std::thread(&Recognizer::Translate, this, settings);
	} catch (...) {
		std::lock_guard lock(m_Mutex);
		m_Translating = false;
		m_TranslationStatus.clear();
		while (!m_Pending.empty()) {
			Publish(std::move(m_Pending.front().Cue), m_Pending.front().Epoch);
			m_Pending.pop_front();
		}
		m_Dirty = true;
	}
}

void Recognizer::StopTranslator()
{
	{
		std::lock_guard lock(m_Mutex);
		// Keep queueing behind the in-flight caption until the translator exits.
		m_TranslatorStop = true;
		m_Queued.notify_one();
	}
	// Also waits for a llama-server it started to end.
	if (m_Translator.joinable())
		m_Translator.join();
	std::lock_guard lock(m_Mutex);
	m_Translating = false;
	while (!m_Pending.empty()) {
		Publish(std::move(m_Pending.front().Cue), m_Pending.front().Epoch);
		m_Pending.pop_front();
	}
	m_TranslationStatus.clear();
	m_Dirty = true;
}

void Recognizer::Reset()
{
	std::lock_guard lock(m_Mutex);
	++m_Generation;
	m_Pending.clear();
	m_Published.clear();
	m_LastSource.clear();
	m_TranslationStatus.clear();
	m_Buffer.Clear();
	m_Skipped = 0;
	m_PausedAt = GetTickCount64(); // A new session starts now, even while paused.
	auto status = std::move(m_Result.Status);
	m_Result = {};
	m_Result.Status = std::move(status);
	m_Dirty = true;
	m_Changed.notify_one();
}

void Recognizer::Stop()
{
	{
		std::lock_guard lock(m_Mutex);
		m_Stop = true;
		m_Queued.notify_one();
		m_Changed.notify_one();
	}
	if (m_Translator.joinable())
		m_Translator.join();
	if (m_Worker.joinable())
		m_Worker.join();
	std::lock_guard lock(m_Mutex);
	m_Translating = false;
	m_TranslatorStop = false;
	while (!m_Pending.empty()) {
		Publish(std::move(m_Pending.front().Cue), m_Pending.front().Epoch);
		m_Pending.pop_front();
	}
	if (!m_TranslationStatus.empty()) {
		m_TranslationStatus.clear();
		m_Dirty = true;
	}
}

void Recognizer::SetPaused(bool paused)
{
	std::lock_guard lock(m_Mutex);
	if (paused == m_Paused)
		return;
	m_Paused = paused;
	if (paused) {
		m_PausedAt = GetTickCount64();
		m_Skipped += (m_Buffer.Dropped() + static_cast<long long>(m_Buffer.Size())) / 3;
	} else {
		m_Skipped += static_cast<long long>(GetTickCount64() - m_PausedAt) * SampleRate / 1000;
	}
	++m_Epoch;
	m_Buffer.Clear();
	m_Result.Partial.clear();
	// No overlap with the audio after the pause, so nothing repeats. Clearing it
	// also hides the caption while paused.
	m_Result.Last.clear();
	m_LastSource.clear();
	// Keep a loading or error message.
	if (m_Running)
		m_Result.Status = ActiveStatus();
	m_Dirty = true;
	m_Changed.notify_one();
}

void Recognizer::Push(const short *data, size_t frames, int channels)
{
	// With spatial audio TVTest does not downmix, so 22.2ch arrives as 24 channels.
	if (!data || frames == 0 || channels < 1 || channels > 32)
		return;
	if (m_Stop.load(std::memory_order_relaxed))
		return;
	constexpr size_t StackFrames = 1024;
	short stackBuffer[StackFrames];
	std::vector<short> heapBuffer;
	const short *mono = data;
	if (channels > 1) {
		short *dest = stackBuffer;
		if (frames > StackFrames) {
			heapBuffer.resize(frames);
			dest = heapBuffer.data();
		}
		for (size_t i = 0; i < frames; ++i) {
			int sum = 0;
			for (int ch = 0; ch < channels; ++ch)
				sum += *data++;
			dest[i] = static_cast<short>(sum / channels);
		}
		mono = dest;
	}
	std::lock_guard lock(m_Mutex);
	if (m_Stop || m_Paused)
		return;
	m_Buffer.Push(mono, frames);
	m_PushedAt = Now();
	m_Changed.notify_one();
}

void Recognizer::NotifyDiscontinuity()
{
	std::lock_guard lock(m_Mutex);
	if (m_Stop || m_Paused)
		return;
	m_Buffer.MarkDiscontinuity();
	m_Changed.notify_one();
}

bool Recognizer::Poll(Transcript &result, std::vector<Transcript::Cue> &added)
{
	std::lock_guard lock(m_Mutex);
	if (!m_Dirty)
		return false;
	result = m_Result;
	added.clear();
	added.swap(m_Published);
	if (m_Running && !m_Paused)
		result.Status += m_TranslationStatus;
	m_Dirty = false;
	return true;
}

// Called under m_Mutex. Pending translations may finish during a pause.
void Recognizer::Publish(Transcript::Cue cue, unsigned epoch)
{
	if (epoch == m_Epoch && !m_Paused) {
		m_Result.Last = cue.Text;
		++m_Result.Revision;
	}
	m_Published.push_back(std::move(cue));
	m_Dirty = true;
}

void Recognizer::SetStatus(const std::wstring &status, bool failed)
{
	std::lock_guard lock(m_Mutex);
	m_Result.Status = status;
	m_Result.Failed = failed;
	m_Dirty = true;
}

bool Recognizer::Abort(void *data)
{
	auto &state = *static_cast<AbortState *>(data);
	return *state.Stop || *state.Generation != state.Expected || *state.Epoch != state.ExpectedEpoch;
}

void Recognizer::Run(RecognizerSettings settings)
{
	whisper_context *ctx = nullptr;
	try {
		// whisper.dll and ggml.dll are delay-loaded. Load them from the plugin's
		// own folder so that their dependencies resolve there too.
		if (!LoadWhisper(settings.Directory)) {
			SetStatus(L"whisper.dll を読み込めません: " + settings.Directory + L"\\whisper.dll", true);
		} else if (GetFileAttributesW(settings.Model.c_str()) == INVALID_FILE_ATTRIBUTES) {
			SetStatus(L"モデルがありません: " + settings.Model, true);
		} else {
			SetStatus(L"モデル読み込み中");
			whisper_log_set(Log, nullptr);
			auto params = whisper_context_default_params();
			params.use_gpu = settings.Gpu;
			ctx = whisper_init_from_file_with_params(Narrow(settings.Model).c_str(), params);
			if (!ctx)
				SetStatus(L"モデルを読み込めません: " + settings.Model, true);
		}
		if (ctx) {
			{
				// whisper.cpp uses the first GPU when asked to and one is available.
				const bool gpu = settings.Gpu && (ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_GPU)
					|| ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_IGPU));
				std::lock_guard lock(m_Mutex);
				m_Device = gpu ? L" (GPU)" : L" (CPU)";
				m_Running = true;
				m_Result.Status = ActiveStatus();
				m_Dirty = true;
			}
			Recognize(settings, ctx);
		}
	} catch (...) {
		{
			std::lock_guard lock(m_Mutex);
			m_Running = false;
		}
		SetStatus(L"認識エラーのため停止しました", true);
	}
	if (ctx)
		whisper_free(ctx);
	// Stay idle until disabled, keeping the error message visible.
	std::unique_lock lock(m_Mutex);
	m_Changed.wait(lock, [&] { return m_Stop.load(); });
}

void Recognizer::Recognize(const RecognizerSettings &settings, whisper_context *ctx)
{
	const size_t step = size_t(std::max(500, settings.StepMs)) * SampleRate / 1000;
	const size_t length = std::max(step * 2, size_t(std::max(2000, settings.LengthMs)) * SampleRate / 1000);

	auto params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
	params.n_threads = std::max(1, settings.Threads);
	params.language = settings.Language.c_str();
	params.translate = false;
	params.no_context = true;       // Conditioning on earlier text tends to loop.
	params.print_progress = false;
	params.print_realtime = false;
	params.print_special = false;
	params.print_timestamps = false;
	params.suppress_blank = true;
	params.suppress_nst = true;     // No "(音楽)" style non-speech tokens
	params.temperature_inc = 0.0f;  // No fallback decoding. Faster, fewer hallucinations.
	params.no_speech_thold = 0.6f;

	AbortState abort{&m_Stop, &m_Generation, 0, &m_Epoch, 0};
	params.abort_callback = Abort;
	params.abort_callback_user_data = &abort;

	Decimator filter;
	std::vector<short> input;
	std::vector<float> window;  // 16 kHz mono, the audio being recognized
	std::vector<float> boosted; // window after automatic gain
	long long windowStart = 0;  // Position of window[0] since the session started
	long long lastCueStart = 0; // Monotonic lower bound for cue start times in this session
	unsigned long long windowEndTime = 0; // When the last sample of the window arrived
	unsigned generation = ~0u, epoch = 0;

	for (;;) {
		bool beforeGap = false; // The window ends at a gap: commit it before the reset.
		{
			std::unique_lock lock(m_Mutex);
			m_Changed.wait(lock, [&] {
				return m_Stop || m_Generation != generation || m_Epoch != epoch
					|| m_Buffer.Size() >= step * 3 || m_Buffer.GapPending();
			});
			if (m_Stop)
				return;
			if (m_Generation != generation || m_Epoch != epoch) {
				// Channel change, reset or clear starts a new session. Pause and
				// resume only drop the audio not yet recognized.
				if (m_Generation != generation) {
					windowStart = 0;
					lastCueStart = 0;
				} else {
					windowStart += static_cast<long long>(window.size());
				}
				windowStart += m_Skipped;
				m_Skipped = 0;
				generation = m_Generation;
				epoch = m_Epoch;
				filter = Decimator();
				window.clear();
				continue;
			}
			if (m_Buffer.Dropped() || m_Buffer.Discontinuous()) {
				// A gap breaks both the filter history and the recognition window.
				// After a discontinuity the window was already committed below.
				windowStart += static_cast<long long>(window.size()) + m_Buffer.Dropped() / 3;
				window.clear();
				filter = Decimator();
				m_LastSource.clear();
				m_Result.Partial.clear();
				m_Dirty = true;
			}
			beforeGap = m_Buffer.Read(input);
			windowEndTime = m_PushedAt;
		}
		for (size_t i = 0; i < input.size(); i += 3)
			window.push_back(filter.Convert(&input[i]));

		auto keepTail = [&](size_t keep) {
			if (window.size() > keep) {
				windowStart += window.size() - keep;
				window.erase(window.begin(), window.end() - keep);
			}
		};

		// Skip inference when the whole window is silent.
		const float level = Rms(window.data(), window.data() + window.size());
		if (level < settings.SilenceLevel) {
			keepTail(KeepSamples);
			std::lock_guard lock(m_Mutex);
			if (generation == m_Generation && epoch == m_Epoch)
				m_LastSource.clear(); // The old overlap was replaced by silence.
			if (generation == m_Generation && !m_Result.Partial.empty()) {
				m_Result.Partial.clear();
				m_Dirty = true;
			}
			continue;
		}

		// Commit at a pause in speech or when the window gets too long.
		const auto quiet = [&](size_t samples) {
			return window.size() > samples && Rms(window.data() + window.size() - samples,
				window.data() + window.size()) < std::max(settings.SilenceLevel, level * 0.35f);
		};
		// Read once per window. The panel can switch translation at any time.
		const bool translating = m_Translating;
		// At short intervals, allow one more inference when a hard cut would
		// leave a fraction of a spoken word in the next window.
		const bool grace = translating && step <= SampleRate
			&& window.size() < length + step && !quiet(TailSamples);
		const bool limit = window.size() >= length && !grace;
		// With frequent inference a short pause inside a sentence can land
		// exactly on the end of a window. Give it a little more context.
		const size_t pause = translating && step < SampleRate ? SampleRate * 95 / 100 : TailSamples;
		// Before a gap, commit what was heard: the window is reset next.
		bool commit = beforeGap || limit || (window.size() >= step * 2 && quiet(pause));

		abort.Expected = generation;
		abort.ExpectedEpoch = epoch;
		const auto &audio = AudioGain::Apply(window, level, boosted);
		if (whisper_full(ctx, params, audio.data(), static_cast<int>(audio.size())) != 0) {
			// Aborted by Stop() or Reset(): the loop starts over. Otherwise drop
			// this window so that a failure does not let it grow without limit.
			if (!Abort(&abort))
				keepTail(KeepSamples);
			continue;
		}

		struct RawSegment {
			long long Start, End;
			unsigned long long Clock;
			std::wstring Text;
		};
		std::vector<RawSegment> segments;
		long long firstOffset = 0;
		std::wstring text;
		const long long windowSamples = static_cast<long long>(window.size());
		const long long windowEnd = windowStart + windowSamples;
		const int count = whisper_full_n_segments(ctx);
		for (int i = 0; i < count; ++i) {
			if (whisper_full_get_segment_no_speech_prob(ctx, i) > params.no_speech_thold)
				continue;
			auto segment = Trim(Widen(whisper_full_get_segment_text(ctx, i)));
			if (segment.empty())
				continue;
			// Timestamps are in 10 ms units. Clamp inside the current window so
			// out-of-range or negative Whisper timestamps cannot break formatting.
			const long long offset0 = std::clamp(
				whisper_full_get_segment_t0(ctx, i) * SampleRate / 100, 0LL, windowSamples);
			const long long offset1 = std::clamp(
				whisper_full_get_segment_t1(ctx, i) * SampleRate / 100, offset0, windowSamples);
			if (segments.empty())
				firstOffset = offset0;
			const long long t0 = windowStart + offset0;
			const long long t1 = windowStart + offset1;
			// Clock: back from when the end of the window arrived, so that gaps
			// in the audio before the window do not shift it.
			const auto clock = windowEndTime
				- static_cast<unsigned long long>(std::max(0LL, windowEnd - t0)) * (10000000 / SampleRate);
			if (!text.empty() && text.back() < 128 && segment.front() < 128)
				text += L' ';
			text += segment;
			segments.push_back({t0, t1, clock, std::move(segment)});
		}

		if (translating && commit && !limit && !beforeGap && !segments.empty()
				&& !CaptionTiming::SentenceEnd(segments.back().Text) && !quiet(SampleRate * 11 / 10))
			commit = false;

		std::wstring language;
		// Translation may be enabled while whisper_full is running.
		// The translation models for translation alone are told the source language.
		if (commit && settings.Translation.Format != TranslationFormat::Generic) {
			// Use the language of this window, including when Language=auto.
			if (const auto code = whisper_lang_str(whisper_full_lang_id(ctx)))
				language = Widen(code);
		}

		std::lock_guard lock(m_Mutex);
		if (m_Stop || generation != m_Generation || epoch != m_Epoch)
			continue;
		if (commit) {
			auto previous = std::move(m_LastSource);
			m_LastSource.clear();
			// Deduplicate the leading overlap segment before merging segments for translation.
			size_t beginIndex = 0;
			if (!segments.empty() && CaptionTiming::Replayed(
					previous, segments.front().Text, true, firstOffset, KeepSamples)) {
				beginIndex = 1;
			}
			std::vector<RawSegment> merged;
			for (size_t i = beginIndex; i < segments.size(); ++i) {
				auto &seg = segments[i];
				m_LastSource = seg.Text;
				// A Whisper segment may end mid-sentence. Translate the whole phrase
				// with the first start time and the maximum end time.
				if (translating && !merged.empty() && !CaptionTiming::SentenceEnd(merged.back().Text)) {
					auto &prev = merged.back();
					if (prev.Text.back() < 128 && seg.Text.front() < 128)
						prev.Text += L' ';
					prev.Text += seg.Text;
					prev.End = std::max(prev.End, seg.End);
				} else {
					merged.push_back(std::move(seg));
				}
			}
			for (auto &item : merged) {
				const long long cueStart = std::max(item.Start, lastCueStart);
				lastCueStart = cueStart;
				const auto startMs = cueStart * 1000 / SampleRate;
				const auto endMs = CaptionTiming::EndMilliseconds(startMs, item.End * 1000 / SampleRate);
				Transcript::Cue cue{FormatTime(startMs), FormatTime(endMs),
					FormatClock(item.Clock), std::move(item.Text)};
				if (m_Translating) { // Under the lock, so that the translation thread is running.
					m_Pending.push_back({std::move(cue), epoch, language});
					m_Queued.notify_one();
				} else {
					Publish(std::move(cue), epoch);
				}
			}
			m_Result.Partial.clear();
		} else {
			m_Result.Partial = std::move(text);
		}
		m_Result.Status = ActiveStatus();
		m_Dirty = true;
		if (commit)
			keepTail(KeepSamples);
	}
}
