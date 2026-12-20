// Checks the track processor without a host: bit-exact pass-through, zero latency, EQ shapes,
// compressor curve, dynamic and keyed bands, de-esser, ducker, width and pan, click-free
// changes, and CPU cost. Build with CMake (target processor_check) or:
//   clang++ -std=c++20 -O2 -I plugin/Source plugin/tests/processor_check.cpp -o processor_check
#include "Dsp.h"
#include <chrono>
#include <cstdio>
#include <random>
#include <vector>

using namespace qualia;

static int failures = 0;
static void expect (bool ok, const char* what, double value = NAN)
{
    if (std::isnan (value)) std::printf ("%s  %s\n", ok ? "pass" : "FAIL", what);
    else                    std::printf ("%s  %s  (%.3f)\n", ok ? "pass" : "FAIL", what, value);
    if (! ok) ++failures;
}

static constexpr double sr = 48000.0;
static constexpr int block = 512;

struct Run
{
    std::vector<float> l, r;
};

// Runs a stereo signal through a fresh processor in blocks; settingsAt(blockIndex) may change settings.
template <typename Gen, typename SettingsAt>
static Run run (int seconds10ths, Gen gen, SettingsAt settingsAt, KeyInput key = {}, int channels = 2)
{
    TrackProcessor p;
    p.prepare (sr, channels);
    const int total = (int) (sr * seconds10ths / 10);
    Run out { std::vector<float> ((size_t) total), std::vector<float> ((size_t) total) };
    for (int i = 0; i < total; ++i) { out.l[(size_t) i] = gen (i, 0); out.r[(size_t) i] = gen (i, 1); }
    KeyOutput ko; Meters m;
    for (int b = 0; b * block < total; ++b)
    {
        const int n = std::min (block, total - b * block);
        float* ch[2] = { out.l.data() + b * block, out.r.data() + b * block };
        const Settings s = settingsAt (b);
        p.process (ch, channels, n, s, key, ko, m);
    }
    return out;
}

static double rmsDb (const std::vector<float>& x, size_t from)
{
    double s = 0;
    for (size_t i = from; i < x.size(); ++i) s += (double) x[i] * x[i];
    return 10.0 * std::log10 (s / (double) (x.size() - from) + 1e-30);
}

static auto sine (double freq, double amp)
{
    return [=] (int i, int) { return (float) (amp * std::sin (2.0 * M_PI * freq * i / sr)); };
}

static auto fixed (Settings s) { return [=] (int) { return s; }; }

// Gain in dB that settings apply to a sine at freq, measured after settling.
static double sineGain (const Settings& s, double freq, double amp = 0.25, KeyInput key = {})
{
    const auto dry = run (10, sine (freq, amp), fixed (Settings {}), key);
    const auto wet = run (10, sine (freq, amp), fixed (s), key);
    return rmsDb (wet.l, 24000) - rmsDb (dry.l, 24000);
}

int main()
{
    // Pass-through: default settings leave the audio bit-exact, mono and stereo.
    {
        std::mt19937 rng (7);
        std::uniform_real_distribution<float> u (-1.0f, 1.0f);
        std::vector<float> noise (48000);
        for (auto& v : noise) v = u (rng);
        for (int channels : { 1, 2 })
        {
            const auto out = run (10, [&] (int i, int c) { return noise[(size_t) i] * (c ? 0.5f : 1.0f); }, fixed (Settings {}), {}, channels);
            bool exact = true;
            for (size_t i = 0; i < noise.size(); ++i)
                exact = exact && out.l[i] == noise[i] && (channels == 1 || out.r[i] == noise[i] * 0.5f);
            expect (exact, channels == 1 ? "defaults: mono pass-through is bit-exact" : "defaults: stereo pass-through is bit-exact");
        }
    }
    // Zero latency: an impulse through a bell comes out starting at sample 0.
    {
        Settings s; s.bands[2].gainDb = 6.0f;
        const auto out = run (1, [] (int i, int) { return i == 0 ? 1.0f : 0.0f; }, fixed (s));
        expect (TrackProcessor {}.latencySamples() == 0 && std::fabs (out.l[0]) > 0.9f, "latency: zero samples, impulse starts at sample 0", out.l[0]);
    }
    // EQ shapes.
    {
        Settings s; s.bands[2] = { 1000.0f, 6.0f, 1.0f };
        const double g = sineGain (s, 1000.0);
        expect (std::fabs (g - 6.0) < 0.1, "bell +6 dB at 1 kHz: +6 dB at 1 kHz", g);
        const double off = sineGain (s, 100.0);
        expect (std::fabs (off) < 0.3, "bell +6 dB at 1 kHz: about 0 dB at 100 Hz", off);
    }
    {
        Settings s; s.bands[0] = { 150.0f, 4.0f, 0.7f };
        const double g = sineGain (s, 30.0);
        expect (std::fabs (g - 4.0) < 0.3, "low shelf +4 dB at 150 Hz: about +4 dB at 30 Hz", g);
        Settings h; h.bands[4] = { 6000.0f, -5.0f, 0.7f };
        const double gh = sineGain (h, 18000.0);
        expect (std::fabs (gh + 5.0) < 0.5, "high shelf -5 dB at 6 kHz: about -5 dB at 18 kHz", gh);
    }
    {
        Settings s; s.highPassOn = true; s.highPassHz = 100.0f;
        const double low = sineGain (s, 25.0), pass = sineGain (s, 1000.0);
        expect (low < -20.0, "high-pass at 100 Hz: 25 Hz cut by more than 20 dB", low);
        expect (std::fabs (pass) < 0.05, "high-pass at 100 Hz: 1 kHz unchanged", pass);
    }
    // Compressor.
    {
        Settings s; s.compThresholdDb = -20; s.compRatio = 4; s.compKneeDb = 0;
        const double r = TrackProcessor::compReduction (-8.0, s);
        expect (std::fabs (r - 9.0) < 1e-9, "compressor curve: 12 dB over at 4:1 gives 9 dB reduction", r);
        s.compKneeDb = 6;
        expect (TrackProcessor::compReduction (-23.5, s) == 0.0 && TrackProcessor::compReduction (-20.0, s) > 0.0,
                "compressor knee: no reduction below the knee, some at threshold");
        s.compOn = true; s.compAttackMs = 1; s.compReleaseMs = 50;
        const double g = sineGain (s, 1000.0, 0.4);   // peak -7.96 dB, 12 dB over
        expect (g < -6.0 && g > -10.0, "compressor on a loud sine: about 8 to 9 dB quieter", g);
        s.compThresholdDb = 0;
        expect (std::fabs (sineGain (s, 1000.0, 0.4)) < 0.01, "compressor below threshold: unchanged");
        s.compMakeupDb = 3;
        expect (std::fabs (sineGain (s, 1000.0, 0.4) - 3.0) < 0.01, "compressor makeup: +3 dB");
    }
    // Dynamic band, own detector.
    {
        Settings s; s.bands[3] = { 3000.0f, 0.0f, 1.0f, true, -30.0f, -6.0f };
        const double loud = sineGain (s, 3000.0, 0.5), quiet = sineGain (s, 3000.0, 0.003);
        expect (std::fabs (loud + 6.0) < 0.3, "dynamic band: a loud 3 kHz note is cut by its 6 dB range", loud);
        expect (std::fabs (quiet) < 0.05, "dynamic band: a quiet 3 kHz note is left alone", quiet);
    }
    // Keyed band: guitars dip at 3 kHz only while the vocal sings there.
    {
        Settings s; s.bands[3] = { 3000.0f, 0.0f, 1.0f, true, -30.0f, -4.0f, true };
        KeyInput singing; singing.valid = true; singing.bandDb[3] = -10.0f;
        KeyInput silent; silent.valid = true;
        const double dip = sineGain (s, 3000.0, 0.25, singing), none = sineGain (s, 3000.0, 0.25, silent);
        const double stale = sineGain (s, 3000.0, 0.25, KeyInput {});
        expect (std::fabs (dip + 4.0) < 0.3, "keyed band: dips 4 dB while the key track is loud in that band", dip);
        expect (std::fabs (none) < 0.05 && std::fabs (stale) < 0.05, "keyed band: no dip when the key is quiet or missing");
    }
    // De-esser.
    {
        Settings s; s.deEsserOn = true; s.deEsserHz = 6500; s.deEsserThresholdDb = -30; s.deEsserRangeDb = -6;
        const double ess = sineGain (s, 8000.0, 0.5), body = sineGain (s, 200.0, 0.5);
        expect (ess < -3.0, "de-esser: a loud 8 kHz tone is reduced", ess);
        expect (std::fabs (body) < 0.05, "de-esser: a 200 Hz tone is unchanged", body);
    }
    // Ducker.
    {
        Settings s; s.duckOn = true; s.duckThresholdDb = -40; s.duckDepthDb = -3;
        KeyInput kick; kick.valid = true; kick.broadDb = -10.0f;
        const double g = sineGain (s, 80.0, 0.25, kick);
        expect (std::fabs (g + 3.0) < 0.1, "ducker: 3 dB dip while the key track plays", g);
        expect (std::fabs (sineGain (s, 80.0, 0.25, KeyInput {})) < 0.01, "ducker: no dip without a key");
    }
    // Width and pan.
    {
        Settings s; s.width = 0;
        const auto out = run (2, [] (int i, int c) { return (float) (0.3 * std::sin (i * (c ? 0.01 : 0.02))); }, fixed (s));
        bool mono = true;
        for (size_t i = 4800; i < out.l.size(); ++i) mono = mono && std::fabs (out.l[i] - out.r[i]) < 1e-6f;
        expect (mono, "width 0: left equals right");
        Settings p; p.pan = 1;
        const auto panned = run (5, sine (500.0, 0.3), fixed (p));
        expect (rmsDb (panned.l, 12000) < -80.0 && std::fabs (rmsDb (panned.r, 12000) - rmsDb (run (5, sine (500.0, 0.3), fixed (Settings {})).r, 12000)) < 0.01,
                "pan right: left silent, right unchanged");
    }
    // Click-free change: jumping a bell from 0 to +12 dB mid-note ramps in.
    {
        Settings a, b; b.bands[2] = { 1000.0f, 12.0f, 1.0f };
        const auto out = run (5, sine (1000.0, 0.25), [&] (int i) { return i < 40 ? a : b; });
        double maxStep = 0;
        for (size_t i = 1; i < out.l.size(); ++i) maxStep = std::max (maxStep, (double) std::fabs (out.l[i] - out.l[i - 1]));
        const double sineStep = 0.25 * 3.98 * 2.0 * M_PI * 1000.0 / sr;   // largest step of the final +12 dB sine
        expect (maxStep <= sineStep * 1.02, "smoothing: no step larger than the boosted sine's own", maxStep / sineStep);
    }

    // CPU: one track instance with every stage on, as a share of real time.
    {
        Settings s;
        s.highPassOn = true; s.highPassHz = 90;
        for (auto& bd : s.bands) { bd.gainDb = 2.0f; bd.dynamic = true; }
        s.bands[3].keyed = true;
        s.deEsserOn = s.compOn = s.duckOn = true;
        KeyInput key; key.valid = true; key.broadDb = -20; key.bandDb[3] = -20;
        TrackProcessor p; p.prepare (sr, 2);
        std::vector<float> l (block), r (block);
        KeyOutput ko; Meters m;
        const int blocks = (int) (sr * 20 / block);   // 20 seconds of audio
        const auto t0 = std::chrono::steady_clock::now();
        for (int b = 0; b < blocks; ++b)
        {
            for (int i = 0; i < block; ++i) { l[(size_t) i] = 0.3f * std::sin ((b * block + i) * 0.05f); r[(size_t) i] = l[(size_t) i]; }
            float* ch[2] = { l.data(), r.data() };
            p.process (ch, 2, block, s, key, ko, m);
        }
        const double seconds = std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count();
        const double share = seconds / 20.0 * 100.0;
        std::printf ("info  CPU per instance, everything on: %.3f%% of one core; 60 instances: %.1f%%\n", share, share * 60);
        expect (share * 60 < 50.0, "CPU: 60 fully loaded instances use under half of one core");
    }

    std::printf (failures ? "\n%d check(s) failed\n" : "\nAll checks passed\n", failures);
    return failures ? 1 : 0;
}
