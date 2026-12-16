#pragma once
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

// Automatic gain before inference. Quiet audio (a player turned down, a soft
// voice) is often dropped by Whisper as no speech, so raise the window to a
// typical speech level. Silence detection still uses the raw level.
namespace AudioGain {
constexpr float TargetRms = 0.1f; // About -20 dBFS
constexpr float MaxGain = 20.0f;  // About +26 dB. More mostly raises noise.
constexpr float PeakLimit = 0.9f; // Headroom: never clip

// Gain for a window with this RMS level and peak. Never attenuates.
inline float Gain(float rms, float peak)
{
	if (!std::isfinite(rms) || !std::isfinite(peak) || rms <= 0.0f || peak <= 0.0f)
		return 1.0f;
	const float gain = std::min({MaxGain, TargetRms / rms, PeakLimit / peak});
	return std::isfinite(gain) ? std::max(1.0f, gain) : 1.0f;
}

inline float Peak(const std::vector<float> &samples)
{
	float peak = 0.0f;
	for (float sample : samples) {
		if (!std::isfinite(sample))
			return std::numeric_limits<float>::quiet_NaN();
		peak = std::max(peak, std::abs(sample));
	}
	return peak;
}

// Returns the samples to recognize: input itself, or a boosted copy in output.
inline const std::vector<float> &Apply(const std::vector<float> &input, float rms,
	std::vector<float> &output)
{
	const float gain = Gain(rms, Peak(input));
	if (gain < 1.05f)
		return input;
	output.resize(input.size());
	std::transform(input.begin(), input.end(), output.begin(),
		[gain](float sample) { return sample * gain; });
	return output;
}
} // namespace AudioGain
