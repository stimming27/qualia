// Sample peak, RMS and full-scale detection, matching dist/measure.js (MEASURE_VERSION 1).
// Pure C++ with no JUCE dependency, so the plug-in and tests/spike_check.cpp share it.
// Safe on the audio thread: no allocation, no locks.
#pragma once

#include <cmath>
#include <cstdint>
#include <optional>

namespace qualia
{

constexpr int measureVersion = 1;
constexpr int maxChannels = 2;
// Same threshold as measure.js: the largest positive 16-bit value.
constexpr double fullScale = 1.0 - 1.0 / 32768.0;

// Exact equality without -Wfloat-equal noise. Exact comparison is intended where it is used.
inline bool same (double a, double b) noexcept { return ! (a < b) && ! (b < a); }

inline std::optional<double> toDb (double value)
{
    if (value > 0.0)
        return 20.0 * std::log10 (value);
    return std::nullopt;
}

struct ChannelStats
{
    double peak = 0.0;
    double sumOfSquares = 0.0;
    int64_t fullScaleSamples = 0;
    int64_t repeatedFullScaleRuns = 0;
    int64_t longestFullScaleRun = 0;
    int64_t run = 0;
    float previous = std::nanf ("");

    void add (const float* data, int count) noexcept
    {
        for (int i = 0; i < count; ++i)
        {
            const float v = data[i];
            const double a = std::fabs ((double) v);
            if (a > peak)
                peak = a;
            sumOfSquares += (double) v * (double) v;

            if (a >= fullScale)
            {
                ++fullScaleSamples;
                run = (run > 0 && same (v, previous)) ? run + 1 : 1;
                if (run == 2)
                    ++repeatedFullScaleRuns;
                if (run > longestFullScaleRun)
                    longestFullScaleRun = run;
            }
            else
            {
                run = 0;
            }
            previous = v;
        }
    }

    double rms (int64_t samples) const noexcept
    {
        return samples > 0 ? std::sqrt (sumOfSquares / (double) samples) : 0.0;
    }
};

struct Measurement
{
    int channelCount = 0;
    int64_t samples = 0;
    ChannelStats channels[maxChannels];

    void reset (int numChannels) noexcept
    {
        channelCount = numChannels < maxChannels ? numChannels : maxChannels;
        samples = 0;
        for (auto& c : channels)
            c = ChannelStats {};
    }

    // channelData[c] points at count samples. Extra channels beyond maxChannels are ignored.
    void add (const float* const* channelData, int count) noexcept
    {
        for (int c = 0; c < channelCount; ++c)
            channels[c].add (channelData[c], count);
        samples += count;
    }

    double peak() const noexcept
    {
        double p = 0.0;
        for (int c = 0; c < channelCount; ++c)
            p = channels[c].peak > p ? channels[c].peak : p;
        return p;
    }
};

} // namespace qualia
