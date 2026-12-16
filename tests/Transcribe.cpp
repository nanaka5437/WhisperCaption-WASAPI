// Integration test of the Recognizer and the WhisperEngine with a real model:
// a 16 kHz mono 16-bit WAV is pushed as 48 kHz audio, as the loopback capture
// does, and the captions are checked.
//   test-transcribe <dll folder> <model> <wav> whole <word> [gpu]
//     Pushes the whole WAV in real time, then silence: a caption has <word>.
//   test-transcribe <dll folder> <model> <wav> gap <seconds> <word> [gpu]
//     Pushes the first <seconds>, marks a gap and pushes silence: the audio
//     before the gap is committed, so a caption has <word>.
#undef NDEBUG
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>
#include "../src/Recognizer.h"

namespace {
std::wstring Wide(const char *text)
{
	const int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
	std::wstring wide(length > 0 ? length - 1 : 0, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, text, -1, wide.data(), length);
	return wide;
}

// 16 kHz mono 16-bit PCM after a 44-byte header, raised to 48 kHz.
std::vector<short> Read48k(const char *path)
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

int main(int argc, char **argv)
{
	if (argc < 6)
		return 2;
	const std::string mode = argv[4];
	const bool gap = mode == "gap";
	const double seconds = gap ? std::atof(argv[5]) : 0;
	const std::wstring word = Wide(argv[gap ? 6 : 5]);
	const int gpuArg = gap ? 7 : 6;

	RecognizerSettings settings;
	settings.Directory = Wide(argv[1]);
	settings.Model = Wide(argv[2]);
	settings.Language = "en";
	settings.Gpu = argc > gpuArg ? std::atoi(argv[gpuArg]) != 0 : true;
	const auto audio = Read48k(argv[3]);
	if (audio.empty())
		return 3;

	Session session;
	session.Recognizer.Start(settings);
	for (int i = 0; i < 1200 && session.Result.Status.rfind(L"認識中", 0) != 0; ++i) {
		if (session.Result.Failed) {
			std::fwprintf(stderr, L"failed: %ls\n", session.Result.Status.c_str());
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
		std::wprintf(L"%ls --> %ls  %ls\n", cue.Start.c_str(), cue.End.c_str(), cue.Text.c_str());
	for (const auto &cue : session.Cues) {
		if (cue.End <= cue.Start) {
			std::printf("cue duration is not positive\n");
			return 5;
		}
	}
	if (!session.Has(word)) {
		std::wprintf(L"no caption has \"%ls\"\n", word.c_str());
		return 1;
	}
	return 0;
}
