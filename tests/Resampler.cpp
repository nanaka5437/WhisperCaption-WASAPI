#undef NDEBUG // The checks below are the test: keep them in Release builds.
#include "../src/Resampler.h"
#include <cassert>
#include <vector>

int main()
{
    for (unsigned rate : {22050u, 44100u, 96000u}) {
        std::vector<float> samples(rate + 1);
        for (unsigned i = 0; i < rate; ++i)
            samples[i] = i % 5 ? static_cast<float>(i % 11) : 0;
        std::vector<float> whole, split;
        Resampler48k{}.Push(samples, rate, [&](float v) { whole.push_back(v); });
        Resampler48k stream;
        for (const auto& sample : samples)
            stream.Push({&sample, 1}, rate, [&](float v) { split.push_back(v); });
        assert(whole.size() == 48001 && whole == split);
    }
    Resampler48k stream;
    std::vector<float> out;
    const float edge[] = {1, 0};
    for (const auto& sample : edge)
        stream.Push({&sample, 1}, 24000, [&](float v) { out.push_back(v); });
    assert((out == std::vector<float>{1, 0.5f, 0}));

    // Zero source rate must not hang and must emit nothing.
    std::vector<float> zeroOut;
    Resampler48k zeroResampler;
    zeroResampler.Push(edge, 0, [&](float v) { zeroOut.push_back(v); });
    assert(zeroOut.empty());
}
