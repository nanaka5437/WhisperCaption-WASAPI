#undef NDEBUG // The checks below are the test: keep them in Release builds.
#include "../src/SpeechCheck.h"
#include <cassert>
#include <cmath>
#include <random>
#include <vector>

namespace {
constexpr int Rate = 16000;
constexpr float Floor = 0.0015f;

float Voiced(const std::vector<float> &audio, float enough = 100)
{
	return SpeechCheck::VoicedSeconds(audio.data(), audio.size(), Floor, enough);
}

// A buzz with the harmonics of a voice, from 0.5 s to 1 s of 2 s
std::vector<float> Voice(double pitch, float level)
{
	std::vector<float> audio(Rate * 2);
	for (int i = Rate / 2; i < Rate; ++i)
		for (int k = 1; k <= 8; ++k)
			audio[i] += level / k * float(std::sin(2 * 3.14159265358979 * pitch * k * i / Rate));
	return audio;
}

std::vector<float> Noise(float level)
{
	std::mt19937 random(1);
	std::normal_distribution<float> normal(0, level);
	std::vector<float> audio(Rate * 2);
	for (auto &sample : audio)
		sample = normal(random);
	return audio;
}

std::vector<int> Kept(const std::vector<int> &tokens)
{
	std::vector<int> out;
	for (size_t i : SpeechCheck::WithoutLoops(tokens))
		out.push_back(tokens[i]);
	return out;
}

std::vector<int> Join(std::vector<int> head, const std::vector<int> &unit, int times, const std::vector<int> &tail = {})
{
	for (int i = 0; i < times; ++i)
		head.insert(head.end(), unit.begin(), unit.end());
	head.insert(head.end(), tail.begin(), tail.end());
	return head;
}
}

int main()
{
	// Voices from low to high, loud or quiet, and in noise of the same level.
	for (double pitch : {90.0, 130.0, 220.0, 350.0, 500.0}) {
		for (float level : {0.3f, 0.01f}) {
			const float seconds = Voiced(Voice(pitch, level));
			assert(seconds > 0.4f && seconds < 0.6f);
		}
		auto mixed = Voice(pitch, 0.1f);
		const auto noise = Noise(0.05f);
		for (size_t i = 0; i < mixed.size(); ++i)
			mixed[i] += noise[i];
		assert(Voiced(mixed) > 0.3f);
	}
	// Not a voice: noise, silence, a level step, rumble, a voice below the floor, nothing.
	for (float level : {0.3f, 0.02f, 0.004f})
		assert(Voiced(Noise(level)) < 0.1f);
	assert(Voiced(std::vector<float>(Rate * 2)) == 0);
	assert(Voiced(std::vector<float>(Rate * 2, 0.2f)) < 0.05f);
	std::vector<float> rumble(Rate * 2);
	for (int i = 0; i < Rate * 2; ++i)
		rumble[i] = 0.2f * float(std::sin(2 * 3.14159265358979 * 25 * i / Rate));
	assert(Voiced(rumble) == 0);
	assert(Voiced(Voice(130, 0.0005f)) == 0);
	assert(Voiced({}) == 0 && Voiced(std::vector<float>(100, 0.1f)) == 0);
	// Stops once there is enough.
	const float some = Voiced(Voice(130, 0.3f), 0.1f);
	assert(some >= 0.1f && some < 0.13f);

	using SpeechCheck::LoopAtEnd;
	assert(LoopAtEnd({}) == 0);
	assert(LoopAtEnd({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17}) == 0);
	assert(LoopAtEnd(Join({1, 2, 3}, {7}, 15)) == 0);
	assert(LoopAtEnd(Join({1, 2, 3}, {7}, 16)) == 1);
	assert(LoopAtEnd(Join({1, 2, 3}, {7, 8, 9, 10}, 4)) == 4);
	assert(LoopAtEnd(Join({1, 2, 3}, {7, 8, 9, 10}, 4, {7})) == 0); // Inside a unit
	assert(LoopAtEnd(Join({1, 2, 3}, {7, 8, 9, 10}, 4, {5})) == 0); // Over
	assert(LoopAtEnd(Join({}, {7, 8, 9, 10, 11, 12, 13, 14, 15}, 2)) == 0);
	assert(LoopAtEnd(Join({}, {7, 8, 9, 10, 11, 12, 13, 14, 15}, 3)) == 9);

	assert(Kept({}).empty());
	assert((Kept({1, 2, 2, 2, 3, 2, 3}) == std::vector<int>{1, 2, 2, 2, 3, 2, 3}));
	const auto cheer = Join({1}, {7, 8, 9}, 5, {2}); // 15 tokens: said, not a loop
	assert(Kept(cheer) == cheer);
	assert((Kept(Join({1, 2}, {7, 8}, 90, {3, 4})) == std::vector<int>{1, 2, 7, 8, 3, 4}));
	assert((Kept(Join({1, 2}, {7, 8, 9}, 60, {7, 3})) == std::vector<int>{1, 2, 7, 8, 9, 7, 3}));
	assert((Kept(Join(Join({1}, {7}, 20, {2}), {5, 6}, 10)) == std::vector<int>{1, 7, 2, 5, 6}));
}
