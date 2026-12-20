// Checks the Phase 4 measurement engine against known signals: EBU R128 loudness and loudness
// range, true peak, critical bands, frame alignment between tracks, masking, each track's
// share of the mix, and the hidden 3 dB vocal drop between two passes.
//   clang++ -std=c++20 -O2 -I plugin/Source plugin/tests/analysis_check.cpp -o analysis_check
#include "Analysis.h"
#include <cstdio>
#include <random>
#include <functional>

using namespace qualia::analysis;

static int failures = 0;
static void expect (bool ok, const char* what, double value = NAN)
{
    if (std::isnan (value)) std::printf ("%s  %s\n", ok ? "pass" : "FAIL", what);
    else                    std::printf ("%s  %s  (%.3f)\n", ok ? "pass" : "FAIL", what, value);
    if (! ok) ++failures;
}

static constexpr double fs = 48000.0;
using Signal = std::vector<std::vector<float>>;   // [channel][sample]

static std::vector<Frame> analyse (const Signal& s, int64_t start = 0, int block = 512)
{
    FrameAnalyzer a; a.prepare (fs, (int) s.size());
    std::vector<Frame> out;
    const int n = (int) s[0].size();
    for (int i = 0; i < n; i += block)
    {
        const int len = std::min (block, n - i);
        const float* ptr[2] = { s[0].data() + i, s.size() > 1 ? s[1].data() + i : nullptr };
        a.feed (start + i, ptr, len, out);
    }
    a.flush (out);
    return out;
}

static Signal sine (int channels, double seconds, double freq, double ampDb, double phase = 0)
{
    const double amp = std::pow (10.0, ampDb / 20.0);
    Signal s ((size_t) channels, std::vector<float> ((size_t) (seconds * fs)));
    for (auto& ch : s)
        for (size_t i = 0; i < ch.size(); ++i)
            ch[i] = (float) (amp * std::sin (2 * M_PI * freq * (double) i / fs + phase));
    return s;
}

static Signal concat (Signal a, const Signal& b)
{
    for (size_t c = 0; c < a.size(); ++c) a[c].insert (a[c].end(), b[c].begin(), b[c].end());
    return a;
}

// Noise shaped by a band-pass, as a stand-in for an instrument; gate() switches it on and off.
static std::vector<float> instrument (unsigned seed, double lo, double hi, double levelDb, size_t n,
                                      std::function<bool (size_t)> gate = nullptr)
{
    std::mt19937 rng (seed);
    std::normal_distribution<double> g (0.0, 1.0);
    const double centre = std::sqrt (lo * hi);
    Biquad bp1 = bandPass (centre, centre / (hi - lo), fs), bp2 = bp1;
    std::vector<float> x (n);
    const double amp = std::pow (10.0, levelDb / 20.0) * 3.0;
    for (size_t i = 0; i < n; ++i)
        x[i] = (float) (amp * bp2.process (bp1.process (g (rng))) * (gate && ! gate (i) ? 0.0 : 1.0));
    return x;
}

int main()
{
    // Loudness, EBU Tech 3341 style.
    {
        const auto f = analyse (sine (2, 20, 1000, -23));
        const double l = loudness (f).integrated;
        expect (std::fabs (l + 23.0) < 0.1, "loudness: stereo 1 kHz sine at -23 dBFS reads -23 LUFS", l);
        const auto m = analyse (sine (1, 10, 1000, 0));
        const double lm = loudness (m).integrated;
        expect (std::fabs (lm + 3.01) < 0.1, "loudness: mono 1 kHz sine at 0 dBFS reads -3.01 LUFS", lm);
        const auto gated = analyse (concat (sine (2, 20, 1000, -23), sine (2, 20, 1000, -90)));
        const double lg = loudness (gated).integrated;
        expect (std::fabs (lg + 23.0) < 0.1, "loudness: near-silence below -70 LUFS is gated out", lg);
        const auto steps = analyse (concat (sine (2, 20, 1000, -20), sine (2, 20, 1000, -30)));
        const double lra = loudness (steps).range;
        expect (std::fabs (lra - 10.0) < 1.0, "loudness range: -20 then -30 LUFS gives 10 LU", lra);
    }
    // True peak: a sine at a quarter of the rate, sampled 45 degrees off its peaks.
    {
        const auto f = analyse (sine (1, 1, fs / 4, 0, M_PI / 4));
        double sp = 0, tp = 0;
        for (const auto& fr : f) { sp = std::max (sp, fr.peak); tp = std::max (tp, fr.truePeak); }
        const double spDb = 20 * std::log10 (sp), tpDb = 20 * std::log10 (tp);
        expect (std::fabs (spDb + 3.01) < 0.05, "true peak test signal: sample peak -3.01 dB", spDb);
        expect (std::fabs (tpDb) < 0.5, "true peak: about 0 dB, above the sample peak", tpDb);
        const auto low = analyse (sine (1, 1, 997, -6));
        double lowTp = 0; for (const auto& fr : low) lowTp = std::max (lowTp, fr.truePeak);
        expect (std::fabs (20 * std::log10 (lowTp) + 6.0) < 0.1, "true peak: a low sine reads its own peak", 20 * std::log10 (lowTp));
    }
    // Critical bands.
    {
        const auto f = analyse (sine (1, 2, 1000, -6));
        const auto s = summarize ("t", "tone", false, f);
        int best = 0; for (int b = 1; b < numBands; ++b) if (s.bandDb[b] > s.bandDb[best]) best = b;
        expect (best == 8 && std::fabs (s.bandDb[8] + 6.0) < 1.0, "bands: a 1 kHz sine at -6 dB lands in the 1 kHz band at about -6 dB", s.bandDb[8]);
        expect (s.bandDb[3] < s.bandDb[8] - 15, "bands: the 350 Hz band is at least 15 dB lower");
    }
    // Low bands stay apart: a 250 Hz voice body must not show up as energy below 100 Hz
    // (the old band-pass filters read it only about 8 dB lower there).
    {
        const auto s = summarize ("t", "body", false, analyse (sine (1, 2, 250, -6)));
        expect (s.bandDb[0] < s.bandDb[2] - 40, "bands: a 250 Hz sine leaves the lowest band (under 100 Hz) at least 40 dB lower", s.bandDb[2] - s.bandDb[0]);
        expect (s.bandDb[1] < s.bandDb[2] - 30, "bands: and the 150 Hz band at least 30 dB lower", s.bandDb[2] - s.bandDb[1]);
        const auto low = summarize ("t", "rumble", false, analyse (sine (1, 2, 60, -6)));
        expect (std::fabs (low.bandDb[0] + 6.0) < 1.0, "bands: a 60 Hz sine reads about -6 dB in the lowest band", low.bandDb[0]);
    }
    // Frame alignment: two tracks with different block sizes produce the same frame numbers.
    {
        const auto sig = sine (2, 2, 440, -12);
        const auto a = analyse (sig, 123456, 512), b = analyse (sig, 123456, 1000);
        bool same = a.size() == b.size();
        for (size_t i = 0; same && i < a.size(); ++i) same = a[i].index == b[i].index && a[i].samples == b[i].samples;
        expect (same && a.front().index == 123456 / 4800, "frames: aligned to the host timeline whatever the block size");
    }

    // A small song: vocal (300 Hz to 4 kHz, sings half the time), guitars (500 Hz to 5 kHz),
    // bass (40 to 250 Hz), hats (6 to 12 kHz). Mono tracks, 12 seconds.
    const size_t n = (size_t) (12 * fs);
    auto sings = [] (size_t i) { return (i / 24000) % 2 == 0; };   // half-second phrases
    const std::vector<float> vocal = instrument (1, 300, 4000, -18, n, sings);
    const std::vector<float> guitars = instrument (2, 500, 5000, -16, n);
    const std::vector<float> bass = instrument (3, 40, 250, -14, n);
    const std::vector<float> hats = instrument (4, 6000, 12000, -26, n);
    const std::vector<float> guitars2 = instrument (5, 500, 5000, -16, n);   // a second take of the same part
    auto mixOf = [&] (double vocalGainDb, double stackGainDb = 0)
    {
        const double vg = std::pow (10.0, vocalGainDb / 20.0), sg = std::pow (10.0, stackGainDb / 20.0);
        std::vector<float> m (n);
        for (size_t i = 0; i < n; ++i) m[i] = (float) (vg * vocal[i] + sg * (0.8 * guitars[i] + 0.8 * guitars2[i]) + bass[i] + 0.7 * hats[i]);
        return m;
    };
    // A summing stack holding both guitar takes, as Logic feeds it (after the tracks' faders).
    std::vector<float> guitarBus (n);
    for (size_t i = 0; i < n; ++i) guitarBus[i] = (float) (0.8 * guitars[i] + 0.8 * guitars2[i]);
    auto tracksFor = [&] (double vocalGainDb, double stackGainDb = 0)
    {
        std::vector<TrackFrames> t {
            { "v", "Vocal", false, analyse ({ vocal }), false, {} },
            { "g", "Guitars", false, analyse ({ guitars }), false, {} },
            { "b", "Bass", false, analyse ({ bass }), false, {} },
            { "h", "Hats", false, analyse ({ hats }), false, {} },
            { "g2", "Guitars 2", false, analyse ({ guitars2 }), false, {} },
            { "gb", "Guitar Stack", false, analyse ({ guitarBus }), false, {} },
            { "m", "Stereo Out", true, analyse ({ mixOf (vocalGainDb, stackGainDb) }), false, {} } };
        findBuses (t);
        return t;
    };

    // Buses: the guitar stack holds both takes; the two takes do not hold each other.
    {
        const auto t = tracksFor (0);
        bool stack = false, takes = false, others = false;
        for (const auto& x : t)
        {
            if (x.id == "gb") stack = x.bus && x.holds.size() == 2;
            else if (x.id == "g" || x.id == "g2") takes = takes || x.bus;
            else if (! x.main) others = others || x.bus;
        }
        expect (stack, "buses: the guitar stack is found and holds both takes");
        expect (! takes && ! others, "buses: no ordinary track is taken for a bus (two takes of one part included)");
        const auto conflicts = findConflicts (t);
        bool busInConflict = false;
        for (const auto& c : conflicts) busInConflict = busInConflict || c.targetId == "gb" || c.maskerId == "gb";
        expect (! busInConflict, "buses: the stack is not listed as covering its own tracks");
        std::printf ("info  correlation of the guitar takes %.3f, guitars with the stack %.3f\n",
                     waveformCorrelation (t[1], t[4]), waveformCorrelation (t[1], t[5]));
        for (const auto& x : t)
            if (x.bus) { std::printf ("info  bus %s holds", x.name.c_str()); for (auto& h : x.holds) std::printf (" %s", h.c_str()); std::printf ("\n"); }
    }
    // Masking: the guitars hide the vocal in its presence range; the hats hide nobody.
    {
        const auto t = tracksFor (0);
        const auto conflicts = findConflicts (t);
        bool vocalByGuitars = false, hatsMaskSomething = false;
        for (const auto& c : conflicts)
        {
            if (c.target == "Vocal" && c.masker == "Guitars" && c.highHz > 1000) vocalByGuitars = true;
            if (c.masker == "Hats" && c.highHz < 5000) hatsMaskSomething = true;
        }
        if (! conflicts.empty())
            std::printf ("info  top conflict: %s hidden by %s, %.0f to %.0f Hz, %.0f%% of the time, +%.1f dB\n",
                         conflicts[0].target.c_str(), conflicts[0].masker.c_str(), conflicts[0].lowHz, conflicts[0].highHz,
                         conflicts[0].share * 100, conflicts[0].excessDb);
        expect (vocalByGuitars, "masking: the guitars hide the vocal above 1 kHz");
        expect (! hatsMaskSomething, "masking: the hats hide nothing below 5 kHz");
    }
    // Contributions and the hidden 3 dB vocal drop.
    {
        const auto before = tracksFor (0), after = tracksFor (-3);
        double err = 0;
        const auto cb = estimateContributions (before, before.back(), &err);
        const auto ca = estimateContributions (after, after.back());
        for (const auto& c : cb)
            std::printf ("info  %s: estimated gain into %s %.2f dB (noise %.2f)\n", c.name.c_str(), c.parentName.c_str(), c.gainDb, c.noiseDb);
        double guitarGain = -200; std::string guitarParent;
        for (const auto& c : cb) if (c.name == "Guitars") { guitarGain = c.gainDb; guitarParent = c.parentName; }
        expect (guitarParent == "Guitar Stack" && std::fabs (guitarGain - 20 * std::log10 (0.8)) < 0.5,
                "mix share: the guitars' gain into their stack is recovered", guitarGain);

        std::vector<TrackSummary> sb, sa;
        for (const auto& t : before) sb.push_back (summarize (t.id, t.name, t.main, t.frames));
        for (const auto& t : after) sa.push_back (summarize (t.id, t.name, t.main, t.frames));
        const auto changes = comparePasses (sb, sa, cb, ca, 1.0);
        bool found = false;
        for (const auto& c : changes)
        {
            std::printf ("info  change: %s, %s, %+.2f dB\n", c.name.c_str(), c.what.c_str(), c.deltaDb);
            if (c.name == "Vocal" && std::fabs (c.deltaDb + 3.0) < 0.5) found = true;
        }
        expect (found, "pass comparison: the hidden 3 dB vocal drop (fader only) is found on the vocal");
        bool blamesOthers = false;
        for (const auto& c : changes) if (! c.name.empty() && c.name != "Vocal" && c.name != "Stereo Out") blamesOthers = true;
        expect (! blamesOthers, "pass comparison: no other track is blamed");
    }

    // A folder (stack) fader: the stack is named as one change, not each track in it.
    {
        const auto before = tracksFor (0), after = tracksFor (0, -3);
        const auto cb = estimateContributions (before, before.back()), ca = estimateContributions (after, after.back());
        std::vector<TrackSummary> sb, sa;
        for (const auto& t : before) sb.push_back (summarize (t.id, t.name, t.main, t.frames));
        for (const auto& t : after) sa.push_back (summarize (t.id, t.name, t.main, t.frames));
        bool stack = false, others = false;
        for (const auto& c : comparePasses (sb, sa, cb, ca, 1.0))
        {
            std::printf ("info  change: %s, %s, %+.2f dB\n", c.name.c_str(), c.what.c_str(), c.deltaDb);
            if (c.name == "Guitar Stack" && std::fabs (c.deltaDb + 3.0) < 0.5) stack = true;
            else if (c.name != "Stereo Out") others = true;
        }
        expect (stack && ! others, "pass comparison: a 3 dB stack fader move is reported once, on the stack");
    }

    std::printf (failures ? "\n%d check(s) failed\n" : "\nAll checks passed\n", failures);
    return failures ? 1 : 0;
}
