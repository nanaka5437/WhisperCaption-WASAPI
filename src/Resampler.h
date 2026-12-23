#pragma once

#include <cstdint>
#include <span>

// Position in units of 1/48000 input frames, relative to the last sample.
class Resampler48k {
    static constexpr std::int64_t Rate = 48000;
    std::int64_t next = Rate;
    float previous = 0;

public:
    template<class Emit>
    void Push(std::span<const float> samples, std::uint32_t sourceRate, Emit emit)
    {
        if (sourceRate == 0)
            return;
        for (float current : samples) {
            // Wait for the right endpoint even if it is in the next packet.
            while (next <= Rate) {
                emit(next == Rate ? current :
                    previous + (current - previous) * (static_cast<float>(next) / Rate));
                next += sourceRate;
            }
            next -= Rate;
            previous = current;
        }
    }
};
