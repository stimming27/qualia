// The Qualia track processor: gain, six-band EQ with dynamic bands, de-esser, compressor,
// cross-track ducker, stereo width and pan. Plain C++ with no JUCE dependency, so
// tests/processor_check.cpp can test it without a host.
//
// Real-time rules: prepare() allocates nothing either (fixed-size state), process() never
// allocates, locks or blocks. Every filter is a minimum-phase biquad and nothing looks ahead,
// so latency is zero. Settings may jump between blocks; every audible value is smoothed.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace qualia
{

constexpr int numKeyBands = 6;
// Centres of the key bands a track publishes for other tracks' keyed bands and ducker.
constexpr double keyBandHz[numKeyBands] = { 60.0, 250.0, 1000.0, 3000.0, 7000.0, 12000.0 };
constexpr float silentDb = -120.0f;

inline float gainToDb (double g) { return g > 1.0e-6 ? (float) (20.0 * std::log10 (g)) : silentDb; }
inline double dbToGain (double db) { return std::pow (10.0, db / 20.0); }

//==============================================================================
enum class FilterType : int { highPass = 0, lowShelf, bell, highShelf, bandPass };

struct Coeffs
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;

    // RBJ audio EQ cookbook designs.
    static Coeffs make (FilterType type, double freq, double gainDb, double q, double sr)
    {
        freq = std::clamp (freq, 10.0, sr * 0.49);
        q = std::max (q, 0.05);
        const double w = 2.0 * M_PI * freq / sr, cw = std::cos (w), sw = std::sin (w);
        const double A = std::pow (10.0, gainDb / 40.0);
        const double alpha = sw / (2.0 * q);
        double b0, b1, b2, a0, a1, a2;
        switch (type)
        {
            case FilterType::highPass:
                b0 = (1 + cw) / 2; b1 = -(1 + cw); b2 = (1 + cw) / 2;
                a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha;
                break;
            case FilterType::bandPass:   // constant 0 dB peak gain
                b0 = alpha; b1 = 0; b2 = -alpha;
                a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha;
                break;
            case FilterType::bell:
                b0 = 1 + alpha * A; b1 = -2 * cw; b2 = 1 - alpha * A;
                a0 = 1 + alpha / A; a1 = -2 * cw; a2 = 1 - alpha / A;
                break;
            case FilterType::lowShelf:
            case FilterType::highShelf:
            {
                const double sa = 2.0 * std::sqrt (A) * alpha;   // shelf slope set through q
                const double s = type == FilterType::lowShelf ? 1.0 : -1.0;
                b0 = A * ((A + 1) - s * (A - 1) * cw + sa);
                b1 = s * 2 * A * ((A - 1) - s * (A + 1) * cw);
                b2 = A * ((A + 1) - s * (A - 1) * cw - sa);
                a0 = (A + 1) + s * (A - 1) * cw + sa;
                a1 = -s * 2 * ((A - 1) + s * (A + 1) * cw);
                a2 = (A + 1) + s * (A - 1) * cw - sa;
                break;
            }
            default:
                return {};
        }
        return { b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0 };
    }

    // Magnitude response in dB at freq (for tests and the window's curve).
    double magnitudeDb (double freq, double sr) const
    {
        const double w = 2.0 * M_PI * freq / sr;
        const double c1 = std::cos (w), s1 = std::sin (w), c2 = std::cos (2 * w), s2 = std::sin (2 * w);
        const double nr = b0 + b1 * c1 + b2 * c2, ni = -(b1 * s1 + b2 * s2);
        const double dr = 1 + a1 * c1 + a2 * c2, di = -(a1 * s1 + a2 * s2);
        return 10.0 * std::log10 ((nr * nr + ni * ni) / (dr * dr + di * di));
    }
};

struct Biquad
{
    Coeffs c;
    double z1[2] = {}, z2[2] = {};

    void reset() { z1[0] = z1[1] = z2[0] = z2[1] = 0.0; }

    inline float process (float in, int ch) noexcept
    {
        const double x = in;
        const double y = c.b0 * x + z1[ch];
        z1[ch] = c.b1 * x - c.a1 * y + z2[ch];
        z2[ch] = c.b2 * x - c.a2 * y;
        return (float) y;
    }
};

// One-pole smoothing toward a target, advanced once per chunk.
struct Smooth
{
    double value = 0, target = 0;
    bool started = false;

    void set (double t) { target = t; if (! started) { value = t; started = true; } }
    void snap (double t) { target = value = t; started = true; }
    bool moving() const { return value < target || target < value; }
    double next (double coeff, double epsilon)
    {
        value += (target - value) * coeff;
        if (std::fabs (target - value) < epsilon)
            value = target;
        return value;
    }
};

// Attack/release smoothing of a gain reduction in dB (positive = more reduction).
struct Ballistics
{
    double attackCoeff = 0, releaseCoeff = 0, value = 0;

    void setTimes (double attackMs, double releaseMs, double rate)
    {
        attackCoeff = 1.0 - std::exp (-1.0 / (std::max (attackMs, 0.05) * 0.001 * rate));
        releaseCoeff = 1.0 - std::exp (-1.0 / (std::max (releaseMs, 1.0) * 0.001 * rate));
    }
    inline double step (double target) noexcept
    {
        value += (target - value) * (target > value ? attackCoeff : releaseCoeff);
        return value;
    }
};

//==============================================================================
// Settings for one track. Plain values; the plug-in fills them from its parameters each block.
struct BandSettings
{
    float freq = 1000.0f, gainDb = 0.0f, q = 0.7f;
    bool dynamic = false;      // the band moves toward dynRangeDb (a cut) as its detector rises
    float dynThresholdDb = -30.0f, dynRangeDb = -6.0f;
    bool keyed = false;        // detector is another track's level in this band, not this track
};

struct Settings
{
    float inputGainDb = 0.0f;
    bool highPassOn = false;
    float highPassHz = 80.0f;
    // Bands: 0 low shelf, 1-3 bells, 4 high shelf.
    BandSettings bands[5] = { { 100.0f, 0, 0.7f }, { 300.0f, 0, 1.0f }, { 1000.0f, 0, 1.0f },
                              { 3000.0f, 0, 1.0f }, { 8000.0f, 0, 0.7f } };
    bool deEsserOn = false;
    float deEsserHz = 6500.0f, deEsserThresholdDb = -30.0f, deEsserRangeDb = -6.0f;
    bool compOn = false;
    float compThresholdDb = -18.0f, compRatio = 2.0f, compAttackMs = 10.0f, compReleaseMs = 120.0f,
          compKneeDb = 6.0f, compMakeupDb = 0.0f;
    bool duckOn = false;       // full-band ducking keyed from another track
    float duckThresholdDb = -40.0f, duckDepthDb = -3.0f, duckAttackMs = 15.0f, duckReleaseMs = 200.0f;
    float width = 1.0f;        // 0 mono, 1 unchanged, 2 wide
    float pan = 0.0f;          // -1 left to 1 right (balance)
};

// Another track's published key for this block.
struct KeyInput
{
    bool valid = false;
    float broadDb = silentDb;
    float bandDb[numKeyBands] = { silentDb, silentDb, silentDb, silentDb, silentDb, silentDb };
};

// What this track publishes for others, and its meters.
struct KeyOutput
{
    float broadDb = silentDb;
    float bandDb[numKeyBands] = {};
};

struct Meters
{
    float compReductionDb = 0, duckReductionDb = 0, deEsserReductionDb = 0;
    float bandReductionDb[5] = {};
};

inline int nearestKeyBand (double freq)
{
    int best = 0;
    double bestDist = 1e9;
    for (int i = 0; i < numKeyBands; ++i)
    {
        const double d = std::fabs (std::log2 (freq / keyBandHz[i]));
        if (d < bestDist) { bestDist = d; best = i; }
    }
    return best;
}

//==============================================================================
class TrackProcessor
{
public:
    static constexpr int chunk = 32;   // coefficient and dynamics update interval, in samples

    void prepare (double sampleRate, int numChannels)
    {
        rate = sampleRate;
        channels = std::clamp (numChannels, 1, 2);
        smoothCoeff = 1.0 - std::exp (-(double) chunk / (0.02 * rate));   // about 20 ms
        gainCoeffPerSample = 1.0 - std::exp (-1.0 / (0.02 * rate));
        detectorCoeff = 1.0 - std::exp (-1.0 / (0.005 * rate));            // 5 ms mean square
        for (auto& b : bandState) { b.filter.reset(); b.detector.reset(); b.ballistics.setTimes (5, 120, rate / chunk); b.detectorMs = 0; }
        highPass.reset();
        deEss = {}; deEss.ballistics.setTimes (2, 80, rate / chunk);
        for (int i = 0; i < numKeyBands; ++i)
        {
            keyFilters[i].c = Coeffs::make (FilterType::bandPass, keyBandHz[i], 0, 0.9, rate);
            keyFilters[i].reset();
        }
        comp = {};
        duck = {};
        started = false;
    }

    void reset() { prepare (rate, channels); }

    int latencySamples() const { return 0; }

    // Processes in place. channelCount may be 1 or 2.
    void process (float* const* ch, int numChannels, int n, const Settings& s, const KeyInput& key,
                  KeyOutput& keyOut, Meters& meters) noexcept
    {
        const int nc = std::min (numChannels, channels);
        updateTargets (s);
        comp.ballistics.setTimes (s.compAttackMs, s.compReleaseMs, rate);
        duck.ballistics.setTimes (s.duckAttackMs, s.duckReleaseMs, rate / chunk);

        double keySum[numKeyBands] = {}, broadSum = 0;

        for (int start = 0; start < n; start += chunk)
        {
            const int len = std::min (chunk, n - start);
            updateChunk (s, key);

            for (int i = start; i < start + len; ++i)
            {
                float l = ch[0][i];
                float r = nc > 1 ? ch[1][i] : l;

                // Input gain, smoothed per sample.
                inGain.value += (inGain.target - inGain.value) * gainCoeffPerSample;
                if (std::fabs (inGain.target - inGain.value) < 1e-7) inGain.value = inGain.target;
                if (inGain.value != 1.0) { l *= (float) inGain.value; r *= (float) inGain.value; }

                if (hpActive) { l = highPass.process (l, 0); if (nc > 1) r = highPass.process (r, 1); }

                // Detectors for dynamic bands and the de-esser listen to the signal entering the EQ.
                const float mono = nc > 1 ? 0.5f * (l + r) : l;
                for (int b = 0; b < 5; ++b)
                {
                    auto& st = bandState[b];
                    if (st.detectOwn)
                    {
                        const float d = st.detector.process (mono, 0);
                        st.detectorMs += ((double) d * d - st.detectorMs) * detectorCoeff;
                    }
                    if (st.active) { l = st.filter.process (l, 0); if (nc > 1) r = st.filter.process (r, 1); }
                }
                if (deEss.on || deEss.active)
                {
                    const float d = deEss.detector.process (mono, 0);
                    deEss.detectorMs += ((double) d * d - deEss.detectorMs) * detectorCoeff;
                    if (deEss.active) { l = deEss.filter.process (l, 0); if (nc > 1) r = deEss.filter.process (r, 1); }
                }

                // Compressor: feed-forward, stereo-linked peak detector, soft knee, makeup.
                if (comp.on || comp.ballistics.value > 1e-4 || comp.makeup.moving() || comp.makeup.value != 0.0)
                {
                    const double peak = std::max (std::fabs ((double) l), std::fabs ((double) r));
                    const double xDb = peak > 1e-9 ? 20.0 * std::log10 (peak) : -180.0;
                    const double target = comp.on ? compReduction (xDb, s) : 0.0;
                    const double red = comp.ballistics.step (target);
                    comp.makeup.value += (comp.makeup.target - comp.makeup.value) * gainCoeffPerSample;
                    if (std::fabs (comp.makeup.target - comp.makeup.value) < 1e-6) comp.makeup.value = comp.makeup.target;
                    const float g = (float) dbToGain (comp.makeup.value - red);
                    l *= g; r *= g;
                    comp.lastReduction = red;
                }

                // Ducker gain, interpolated across the chunk.
                if (duck.gain != 1.0 || duck.gainTarget != 1.0)
                {
                    duck.gain += (duck.gainTarget - duck.gain) * gainCoeffPerSample * 4.0;
                    if (std::fabs (duck.gainTarget - duck.gain) < 1e-7) duck.gain = duck.gainTarget;
                    l *= (float) duck.gain; r *= (float) duck.gain;
                }

                // Key for other tracks: this track's sound after its own processing, before pan.
                const float k = nc > 1 ? 0.5f * (l + r) : l;
                broadSum += (double) k * k;
                for (int b = 0; b < numKeyBands; ++b)
                {
                    const float y = keyFilters[b].process (k, 0);
                    keySum[b] += (double) y * y;
                }

                // Width (mid/side) and balance pan, stereo only.
                if (nc > 1)
                {
                    width.value += (width.target - width.value) * gainCoeffPerSample;
                    if (std::fabs (width.target - width.value) < 1e-7) width.value = width.target;
                    if (width.value != 1.0)
                    {
                        const double m = 0.5 * (l + r), sd = 0.5 * (l - r) * width.value;
                        l = (float) (m + sd); r = (float) (m - sd);
                    }
                    pan.value += (pan.target - pan.value) * gainCoeffPerSample;
                    if (std::fabs (pan.target - pan.value) < 1e-7) pan.value = pan.target;
                    if (pan.value != 0.0)
                    {
                        l *= (float) (pan.value > 0 ? 1.0 - pan.value : 1.0);
                        r *= (float) (pan.value < 0 ? 1.0 + pan.value : 1.0);
                    }
                }

                ch[0][i] = l;
                if (nc > 1) ch[1][i] = r;
            }
        }

        keyOut.broadDb = n > 0 ? gainToDb (std::sqrt (broadSum / n)) : silentDb;
        for (int b = 0; b < numKeyBands; ++b)
            keyOut.bandDb[b] = n > 0 ? gainToDb (std::sqrt (keySum[b] / n) * 1.4142135) : silentDb;

        meters.compReductionDb = (float) comp.lastReduction;
        meters.duckReductionDb = (float) -gainToDb (duck.gain);
        meters.deEsserReductionDb = (float) deEss.ballistics.value;
        for (int b = 0; b < 5; ++b)
            meters.bandReductionDb[b] = (float) bandState[b].ballistics.value;
    }

    // Static gain computer of the compressor (reduction in dB, positive). Public for tests.
    static double compReduction (double xDb, const Settings& s)
    {
        const double over = xDb - s.compThresholdDb, knee = std::max (0.0, (double) s.compKneeDb);
        const double slope = 1.0 - 1.0 / std::max (1.0, (double) s.compRatio);
        if (2.0 * over < -knee) return 0.0;
        if (knee > 0 && 2.0 * std::fabs (over) <= knee)
            return slope * (over + knee / 2) * (over + knee / 2) / (2.0 * knee);
        return slope * over;
    }

private:
    static constexpr FilterType bandType[5] = { FilterType::lowShelf, FilterType::bell, FilterType::bell,
                                                FilterType::bell, FilterType::highShelf };

    struct BandState
    {
        Biquad filter, detector;
        Smooth freq, gain, q;   // freq in log2(Hz)
        Ballistics ballistics;  // dynamic reduction (dB, positive)
        double detectorMs = 0;
        bool active = false, detectOwn = false;
    };

    struct DeEsser
    {
        Biquad filter, detector;
        Ballistics ballistics;
        Smooth freq;
        double detectorMs = 0;
        bool on = false, active = false;
    };

    struct Comp
    {
        Ballistics ballistics;
        Smooth makeup;
        double lastReduction = 0;
        bool on = false;
    };

    struct Duck
    {
        Ballistics ballistics;
        double gain = 1.0, gainTarget = 1.0;
    };

    void updateTargets (const Settings& s)
    {
        inGain.target = dbToGain (s.inputGainDb);
        if (! started) inGain.value = inGain.target;
        width.target = std::clamp ((double) s.width, 0.0, 2.0);
        pan.target = std::clamp ((double) s.pan, -1.0, 1.0);
        if (! started) { width.value = width.target; pan.value = pan.target; }
        comp.on = s.compOn;
        comp.makeup.target = s.compOn ? s.compMakeupDb : 0.0;
        if (! started) comp.makeup.value = comp.makeup.target;
        hpTarget = s.highPassOn ? std::log2 ((double) s.highPassHz) : -1.0;
        for (int b = 0; b < 5; ++b)
        {
            auto& st = bandState[b];
            const auto& bs = s.bands[b];
            st.freq.set (std::log2 (std::clamp ((double) bs.freq, 20.0, 20000.0)));
            st.gain.set (bs.gainDb);
            st.q.set (std::clamp ((double) bs.q, 0.1, 18.0));
            st.detectOwn = bs.dynamic && ! bs.keyed;
            if (! started) { st.freq.snap (st.freq.target); st.gain.snap (st.gain.target); st.q.snap (st.q.target); }
        }
        deEss.on = s.deEsserOn;
        deEss.freq.set (std::log2 (std::clamp ((double) s.deEsserHz, 2000.0, 16000.0)));
        if (! started) deEss.freq.snap (deEss.freq.target);
        started = true;
    }

    void updateChunk (const Settings& s, const KeyInput& key)
    {
        // High-pass: switched on or off by sweeping from or to 10 Hz, so it never clicks.
        {
            const double target = hpTarget > 0 ? hpTarget : std::log2 (10.0);
            if (! hpStarted) { hpFreq = target; hpStarted = true; }
            hpFreq += (target - hpFreq) * smoothCoeff;
            if (std::fabs (target - hpFreq) < 1e-4) hpFreq = target;
            hpActive = hpTarget > 0 || hpFreq > std::log2 (10.0) + 1e-3;
            if (hpActive)
                highPass.c = Coeffs::make (FilterType::highPass, std::exp2 (hpFreq), 0, 0.7071, rate);
        }

        for (int b = 0; b < 5; ++b)
        {
            auto& st = bandState[b];
            const auto& bs = s.bands[b];
            const double f = std::exp2 (st.freq.next (smoothCoeff, 1e-5));
            const double q = st.q.next (smoothCoeff, 1e-5);
            const double g = st.gain.next (smoothCoeff, 1e-4);

            double detectDb = silentDb;
            if (bs.dynamic && ! bs.keyed)
            {
                st.detector.c = Coeffs::make (FilterType::bandPass, f, 0, std::max (q, 0.5), rate);
                detectDb = 10.0 * std::log10 (st.detectorMs * 2.0 + 1e-12);
            }
            else if (bs.dynamic && key.valid)
            {
                detectDb = key.bandDb[nearestKeyBand (f)];
            }
            const double over = detectDb - bs.dynThresholdDb;
            const double want = bs.dynamic ? std::clamp (over * 0.5, 0.0, (double) -std::min (0.0f, bs.dynRangeDb)) : 0.0;
            const double red = st.ballistics.step (want);

            const double total = g - red;
            st.active = std::fabs (total) > 1e-4;
            if (st.active)
                st.filter.c = Coeffs::make (bandType[b], f, total, q, rate);
            else
                st.filter.c = {};   // identity; keeps the state consistent for the next change
        }

        {
            const double f = std::exp2 (deEss.freq.next (smoothCoeff, 1e-5));
            deEss.detector.c = Coeffs::make (FilterType::bandPass, f, 0, 1.5, rate);
            const double detectDb = 10.0 * std::log10 (deEss.detectorMs * 2.0 + 1e-12);
            const double want = deEss.on ? std::clamp ((detectDb - s.deEsserThresholdDb) * 0.5, 0.0,
                                                       (double) -std::min (0.0f, s.deEsserRangeDb)) : 0.0;
            const double red = deEss.ballistics.step (want);
            deEss.active = red > 1e-4;
            deEss.filter.c = deEss.active ? Coeffs::make (FilterType::highShelf, f, -red, 0.7, rate) : Coeffs {};
        }

        {
            double want = 0.0;
            if (s.duckOn && key.valid)
                want = std::clamp ((double) key.broadDb - s.duckThresholdDb, 0.0, (double) -std::min (0.0f, s.duckDepthDb));
            const double red = duck.ballistics.step (want);
            duck.gainTarget = red > 1e-4 ? dbToGain (-red) : 1.0;
        }
    }

    double rate = 48000.0;
    int channels = 2;
    double smoothCoeff = 0.1, gainCoeffPerSample = 0.001, detectorCoeff = 0.004;
    bool started = false, hpStarted = false, hpActive = false;
    double hpTarget = -1.0, hpFreq = 0.0;
    Smooth inGain, width, pan;
    Biquad highPass;
    BandState bandState[5];
    DeEsser deEss;
    Comp comp;
    Duck duck;
    Biquad keyFilters[numKeyBands];
};

} // namespace qualia
