#pragma once
#include <cmath>
#include <cstddef>
#include <vector>

// Signs of text that Whisper made up. In a pause it tends to write a stock
// phrase such as "ご視聴ありがとうございました", and a decode can get stuck
// repeating a few words. The large-v3 models give a no-speech probability of
// about 0 in both cases, so look at the audio and the tokens instead.
namespace SpeechCheck {
// Seconds of voice in 16 kHz audio: the 20 ms steps where the sound repeats
// itself 80 to 400 times a second, as vowels do. Pauses with breath, room or
// line noise have next to none, however loud. Steps with an RMS below floor do
// not count. Stops at enough.
inline float VoicedSeconds(const float *audio, size_t count, float floor, float enough)
{
	constexpr size_t Frame = 160, Step = 80, MinLag = 9, MaxLag = 50; // At 4 kHz
	constexpr float StepSeconds = 0.02f, Similar = 0.7f;
	std::vector<float> x(count / 4);
	float last = 0, high = 0;
	for (size_t i = 0; i < x.size(); ++i) {
		const float *p = audio + i * 4;
		const float sample = (p[0] + p[1] + p[2] + p[3]) / 4;
		high = sample - last + 0.9f * high; // Without rumble and DC
		last = sample;
		x[i] = high;
	}
	float seconds = 0;
	for (size_t at = 0; at + Frame + MaxLag <= x.size() && seconds < enough; at += Step) {
		const float *a = x.data() + at;
		float energy = 0;
		for (size_t i = 0; i < Frame; ++i)
			energy += a[i] * a[i];
		if (!(energy >= floor * floor * Frame) || energy <= 0)
			continue;
		// A voice has a peak at its period. Slow waves are similar at any short
		// lag, but without a peak.
		float r[MaxLag + 1]{};
		for (size_t lag = MinLag; lag <= MaxLag; ++lag) {
			float product = 0, other = 0;
			for (size_t i = 0; i < Frame; ++i) {
				product += a[i] * a[i + lag];
				other += a[i + lag] * a[i + lag];
			}
			r[lag] = other > 0 ? product / std::sqrt(energy * other) : 0;
		}
		for (size_t lag = MinLag + 1; lag < MaxLag; ++lag) {
			if (r[lag] > Similar && r[lag] >= r[lag - 1] && r[lag] >= r[lag + 1]) {
				seconds += StepSeconds;
				break;
			}
		}
	}
	return seconds;
}

// A loop is a unit of up to 32 tokens, 3 times or more in a row and 16 tokens
// or more in all. "No, no, no, no!" and a slogan said three times are shorter.
constexpr size_t LoopUnit = 32, LoopTimes = 3, LoopTokens = 16;

inline bool IsLoop(size_t length, size_t unit)
{
	return length >= unit * LoopTimes && length >= LoopTokens;
}

// The unit when the tokens end in a loop, after a whole number of units. Else 0.
inline size_t LoopAtEnd(const std::vector<int> &tokens)
{
	const size_t count = tokens.size();
	for (size_t unit = 1; unit <= LoopUnit && unit * LoopTimes <= count; ++unit) {
		size_t length = unit;
		while (length < count && tokens[count - 1 - length] == tokens[count - 1 - length + unit])
			++length;
		if (IsLoop(length, unit) && length % unit == 0)
			return unit;
	}
	return 0;
}

// Indices of the tokens to keep so that each loop is said once.
inline std::vector<size_t> WithoutLoops(const std::vector<int> &tokens)
{
	std::vector<size_t> keep;
	const size_t count = tokens.size();
	for (size_t begin = 0; begin < count;) {
		size_t length = 1, kept = 1;
		for (size_t unit = 1; unit <= LoopUnit && begin + unit * LoopTimes <= count; ++unit) {
			size_t end = begin + unit;
			while (end < count && tokens[end] == tokens[end - unit])
				++end;
			if (IsLoop(end - begin, unit)) {
				length = end - begin;
				kept = unit + length % unit; // Ends as the loop does, so that what follows fits.
				break;
			}
		}
		for (size_t i = 0; i < kept; ++i)
			keep.push_back(begin + i);
		begin += length;
	}
	return keep;
}
}
