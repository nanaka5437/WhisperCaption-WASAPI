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
#include <cstdio>
#include <cstdlib>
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
	std::vector<short> pcm;
	for (size_t i = 44; i + 1 < bytes.size(); i += 2)
		pcm.push_back(*reinterpret_cast<const short *>(&bytes[i]));
	std::vector<short> out;
	for (size_t i = 0; i < pcm.size(); ++i) {
		const int a = pcm[i], b = i + 1 < pcm.size() ? pcm[i + 1] : pcm[i];
		for (int k = 0; k < 3; ++k)
			out.push_back(static_cast<short>(a + (b - a) * k / 3));
	}
	return out;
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
	const double seconds = gap ? std::wcstod(args[4].c_str(), nullptr) : 0;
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
		if (cue.End <= cue.Start) {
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
