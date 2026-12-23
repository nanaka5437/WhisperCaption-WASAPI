// Integration test of the Recognizer and an engine with a real model:
// a 16 kHz mono 16-bit WAV is pushed as 48 kHz audio, as the loopback capture
// does, and the captions are checked.
//   test-transcribe <dll folder> <model> <wav> whole <word> [options]
//     Pushes the whole WAV in real time, then silence: a caption has <word>.
//   test-transcribe <dll folder> <model> <wav> gap <seconds> <word> [options]
//     Pushes the first <seconds>, marks a gap and pushes silence: the audio
//     before the gap is committed, so a caption has <word>.
// Options: vad=<Silero VAD model> for a Parakeet model, lang=<language>
// (default en), gpu=0 for the CPU.
#undef NDEBUG
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <string>
#include <vector>
#include "../src/Recognizer.h"

namespace {
// 16 kHz mono 16-bit PCM after a 44-byte header, raised to 48 kHz.
// Prints a line as UTF-8.
void Print(FILE *stream, const std::wstring &text)
{
	const int length = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
	std::string utf8(length, '\0');
	WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), utf8.data(), length, nullptr, nullptr);
	std::fprintf(stream, "%s\n", utf8.c_str());
}

std::vector<short> Read48k(const std::wstring &path)
{
	std::ifstream file(path, std::ios::binary);
	std::vector<char> bytes((std::istreambuf_iterator<char>(file)), {});
	if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) != 0
			|| std::memcmp(bytes.data() + 8, "WAVE", 4) != 0)
		return {};

	size_t dataOffset = 0;
	size_t dataSize = 0;
	for (size_t pos = 12; pos + 8 <= bytes.size();) {
		std::uint32_t chunkSize = 0;
		std::memcpy(&chunkSize, bytes.data() + pos + 4, sizeof(chunkSize));
		const size_t body = pos + 8;
		if (body > bytes.size())
			break;
		const size_t avail = std::min<size_t>(chunkSize, bytes.size() - body);
		if (std::memcmp(bytes.data() + pos, "data", 4) == 0) {
			dataOffset = body;
			dataSize = avail;
			break;
		}
		const size_t step = 8 + static_cast<size_t>(chunkSize) + (chunkSize & 1u);
		if (step > bytes.size() - pos)
			break;
		pos += step;
	}

	std::vector<short> pcm;
	const size_t dataEnd = dataOffset + dataSize;
	for (size_t i = dataOffset; i + 1 < dataEnd; i += 2) {
		short sample = 0;
		std::memcpy(&sample, bytes.data() + i, sizeof(sample));
		pcm.push_back(sample);
	}
	std::vector<short> out;
	for (size_t i = 0; i < pcm.size(); ++i) {
		const int a = pcm[i], b = i + 1 < pcm.size() ? pcm[i + 1] : pcm[i];
		for (int k = 0; k < 3; ++k)
			out.push_back(static_cast<short>(a + (b - a) * k / 3));
	}
	return out;
}

long long ParseTimestampMs(const std::wstring &timestamp)
{
	unsigned long long hours = 0;
	unsigned minutes = 0, seconds = 0, millis = 0;
	if (std::swscanf(timestamp.c_str(), L"%llu:%u:%u.%u", &hours, &minutes, &seconds, &millis) != 4)
		return -1;
	return static_cast<long long>(((hours * 60 + minutes) * 60 + seconds) * 1000 + millis);
}

struct Session {
	Recognizer Recognizer;
	std::vector<Transcript::Cue> Cues;
	Transcript Result;

	void Poll()
	{
		std::vector<Transcript::Cue> added;
		if (Recognizer.Poll(Result, added))
			Cues.insert(Cues.end(), added.begin(), added.end());
	}

	// Pushes 48 kHz audio in 100 ms packets at about the real rate.
	void Push(const short *data, size_t frames)
	{
		for (size_t done = 0; done < frames; done += 4800) {
			Recognizer.Push(data + done, std::min<size_t>(4800, frames - done), 1);
			Poll();
			Sleep(100);
		}
	}

	bool Has(const std::wstring &word) const
	{
		for (const auto &cue : Cues)
			if (cue.Text.find(word) != std::wstring::npos)
				return true;
		return false;
	}
};
}

int wmain(int argc, wchar_t **argv) // Wide, for Japanese words and paths
{
	// Captions are printed as UTF-8 (Print): whisper.cpp writes to stderr
	// itself, so the streams stay narrow.
	SetConsoleOutputCP(CP_UTF8);
	RecognizerSettings settings;
	settings.Language = "en";
	std::vector<std::wstring> args;
	for (int i = 1; i < argc; ++i) {
		const std::wstring arg = argv[i];
		if (arg.rfind(L"vad=", 0) == 0)
			settings.VadModel = arg.substr(4);
		else if (arg.rfind(L"lang=", 0) == 0)
		{
			settings.Language.clear();
			for (auto c : arg.substr(5)) // ASCII, such as ja
				settings.Language.push_back(static_cast<char>(c));
		}
		else if (arg.rfind(L"gpu=", 0) == 0)
			settings.Gpu = arg != L"gpu=0";
		else
			args.push_back(arg);
	}
	if (args.size() < 5)
		return 2;
	const bool gap = args[3] == L"gap";
	if (gap && args.size() < 6)
		return 2;
	double seconds = 0;
	if (gap) {
		wchar_t *end = nullptr;
		seconds = std::wcstod(args[4].c_str(), &end);
		if (end == args[4].c_str() || *end != L'\0' || !std::isfinite(seconds) || seconds < 0.0)
			return 2;
	}
	const std::wstring word = args[gap ? 5 : 4];
	settings.Directory = args[0];
	settings.Model = args[1];
	const auto audio = Read48k(args[2]);
	if (audio.empty())
		return 3;

	Session session;
	session.Recognizer.Start(settings);
	for (int i = 0; i < 1200 && session.Result.Status.rfind(L"認識中", 0) != 0; ++i) {
		if (session.Result.Failed) {
			Print(stderr, L"failed: " + session.Result.Status);
			return 4;
		}
		Sleep(100);
		session.Poll();
	}
	if (session.Result.Status.rfind(L"認識中", 0) != 0) {
		Print(stderr, L"timeout: " + session.Result.Status);
		return 4;
	}
	std::printf("status ok\n");

	const size_t frames = gap ? std::min(audio.size(), static_cast<size_t>(seconds * 48000)) : audio.size();
	session.Push(audio.data(), frames);
	if (gap)
		session.Recognizer.NotifyDiscontinuity();
	const std::vector<short> silence(48000 * 3);
	session.Push(silence.data(), silence.size());
	for (int i = 0; i < 300 && !session.Has(word); ++i) {
		Sleep(100);
		session.Poll();
	}
	session.Recognizer.Stop();
	session.Poll();

	for (const auto &cue : session.Cues)
		Print(stdout, cue.Start + L" --> " + cue.End + L"  " + cue.Text);
	for (const auto &cue : session.Cues) {
		const long long startMs = ParseTimestampMs(cue.Start);
		const long long endMs = ParseTimestampMs(cue.End);
		if (startMs < 0 || endMs < 0 || endMs <= startMs) {
			std::printf("cue duration is not positive\n");
			return 5;
		}
	}
	if (!session.Has(word)) {
		Print(stdout, L"no caption has \"" + word + L"\"");
		return 1;
	}
	return 0;
}
