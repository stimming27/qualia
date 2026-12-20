// Checks the plug-in's measurement and Cycle capture without a host.
// The tolerances and expected values follow docs/FIRST_TASK.md, so the plug-in's numbers
// agree with dist/measure.js. Build with CMake (target spike_check) or:
//   clang++ -std=c++20 -I plugin/Source plugin/tests/spike_check.cpp -o spike_check
#include "Capture.h"
#include <cstdio>
#include <functional>
#include <vector>

using namespace qualia;

static int failures = 0;

static void expect (bool ok, const char* what)
{
    std::printf ("%s  %s\n", ok ? "pass" : "FAIL", what);
    if (! ok) ++failures;
}

static bool near (std::optional<double> v, double want, double tol = 0.05)
{
    return v && std::fabs (*v - want) <= tol;
}

static constexpr double rate = 48000.0;
static constexpr double bpm = 120.0;                 // 24000 samples per beat
static constexpr double loopStartBeat = 4.0, loopEndBeat = 8.0;
static constexpr int64_t loopStart = 96000, loopEnd = 192000;

// The song: a 1 kHz sine at amplitude 0.5, with a loud transient just outside the Cycle area.
static float song (int64_t pos, int channel)
{
    if (pos == loopEnd + 100 || pos == loopStart - 50)
        return 0.99f;
    const float s = 0.5f * (float) std::sin (2.0 * M_PI * 1000.0 * (double) pos / rate);
    return channel == 0 ? s : s * 0.5f;   // right channel 6.02 dB lower
}

struct Block { int64_t pos; int size; bool playing = true; bool cycle = true; };

static std::vector<PassResult> run (const std::vector<Block>& blocks)
{
    Capture cap;
    std::vector<PassResult> out;
    std::vector<float> l, r;
    for (const auto& b : blocks)
    {
        l.resize ((size_t) b.size); r.resize ((size_t) b.size);
        // A host that does not split at the Cycle end continues from the Cycle start inside the block.
        for (int i = 0; i < b.size; ++i)
        {
            int64_t p = b.pos + i;
            if (b.cycle && p >= loopEnd) p = loopStart + (p - loopEnd);
            l[(size_t) i] = song (p, 0);
            r[(size_t) i] = song (p, 1);
        }
        const float* ch[2] = { l.data(), r.data() };
        Transport t;
        t.playing = b.playing; t.hasTime = true; t.timeInSamples = b.pos;
        t.hasPpq = true; t.ppq = (double) b.pos / 24000.0; t.bpm = bpm;
        t.looping = b.cycle; t.hasLoop = true; t.loopStartPpq = loopStartBeat; t.loopEndPpq = loopEndBeat;
        PassResult res[2];
        const int n = cap.process (t, ch, 2, b.size, rate, false, res);
        for (int i = 0; i < n; ++i) out.push_back (res[i]);
    }
    return out;
}

// Plays from `from`, in blocks of `size`. When splitAtEnd, the host shortens the block that
// reaches the Cycle end; otherwise it wraps inside the block. Stops after `cycles` wraps.
static std::vector<Block> play (int64_t from, int size, bool splitAtEnd, int cycles, bool cycleOn = true)
{
    std::vector<Block> blocks;
    int64_t pos = from;
    int wraps = 0;
    while (wraps < cycles)
    {
        int n = size;
        if (cycleOn && splitAtEnd && pos + n > loopEnd) n = (int) (loopEnd - pos);
        blocks.push_back ({ pos, n, true, cycleOn });
        pos += n;
        if (cycleOn && pos >= loopEnd) { pos = loopStart + (pos - loopEnd); ++wraps; }
        if (! cycleOn && pos > 300000) break;
    }
    blocks.push_back ({ pos, size, false, cycleOn });   // stop
    return blocks;
}

static void checkMeasurement (const PassResult& p, const char* label)
{
    char buf[200];
    std::snprintf (buf, sizeof buf, "%s: left peak -6.02, RMS -9.03; right 6.02 dB lower; transient outside ignored", label);
    const auto& L = p.m.channels[0];
    const auto& R = p.m.channels[1];
    expect (near (toDb (L.peak), -6.02) && near (toDb (L.rms (p.m.samples)), -9.03)
            && near (toDb (R.peak), -12.04) && near (toDb (R.rms (p.m.samples)), -15.05), buf);
}

int main()
{
    // FIRST_TASK: one-second 1 kHz tone at 48 kHz, amplitude 0.5.
    {
        std::vector<float> tone (48000);
        for (size_t i = 0; i < tone.size(); ++i)
            tone[i] = 0.5f * (float) std::sin (2.0 * M_PI * 1000.0 * (double) i / 48000.0);
        Measurement m; m.reset (1);
        const float* ch[1] = { tone.data() };
        m.add (ch, 48000);
        expect (near (toDb (m.channels[0].peak), -6.02) && near (toDb (m.channels[0].rms (m.samples)), -9.03),
                "tone: -6.02 dBFS sample peak, -9.03 dBFS RMS");

        for (auto& v : tone) v *= (float) std::pow (10.0, -3.0 / 20.0);
        Measurement q; q.reset (1);
        q.add (ch, 48000);
        expect (near (toDb (q.channels[0].peak), -9.02) && near (toDb (q.channels[0].rms (q.samples)), -12.03),
                "revision: lowering by 3 dB lowers peak and RMS by 3 dB");
    }
    // FIRST_TASK: silence and unequal stereo.
    {
        std::vector<float> zero (48000, 0.0f), left (44100);
        for (size_t i = 0; i < left.size(); ++i)
            left[i] = 0.5f * (float) std::sin (2.0 * M_PI * 440.0 * (double) i / 44100.0);
        Measurement s; s.reset (2);
        const float* sc[2] = { zero.data(), zero.data() };
        s.add (sc, 48000);
        expect (! toDb (s.peak()).has_value(), "silence: no dB value");
        Measurement u; u.reset (2);
        const float* uc[2] = { left.data(), zero.data() };
        u.add (uc, 44100);
        expect (toDb (u.channels[0].peak).has_value() && ! toDb (u.channels[1].peak).has_value(),
                "unequal stereo: left measured, right silent");
    }
    // Full scale: repeated equal samples at full scale count as a run.
    {
        std::vector<float> clip { 0.1f, 1.0f, 1.0f, 1.0f, 0.2f, -1.0f, 0.0f };
        Measurement m; m.reset (1);
        const float* ch[1] = { clip.data() };
        m.add (ch, (int) clip.size());
        expect (m.channels[0].fullScaleSamples == 4 && m.channels[0].repeatedFullScaleRuns == 1
                && m.channels[0].longestFullScaleRun == 3, "full scale: 4 samples, 1 repeated run of 3");
    }

    // Capture: host splits the block at the Cycle end.
    {
        const auto passes = run (play (loopStart, 512, true, 2));
        expect (passes.size() == 2 && passes[0].complete && passes[1].complete
                && passes[0].end == PassEnd::cycleEnd, "split host: two complete cycles ended at the Cycle end");
        if (passes.size() >= 2)
        {
            expect (passes[0].firstSample == loopStart && passes[0].endSample == loopEnd
                    && passes[1].firstSample == loopStart, "split host: exact Cycle boundaries");
            checkMeasurement (passes[0], "split host");
        }
    }
    // Capture: host wraps inside a block.
    {
        const auto passes = run (play (loopStart, 500, false, 3));
        expect (passes.size() >= 3 && passes[0].complete && passes[1].complete && passes[2].complete,
                "wrapping host: three complete cycles");
        if (passes.size() >= 2)
        {
            expect (passes[1].firstSample == loopStart && passes[1].endSample == loopEnd
                    && passes[1].m.samples == loopEnd - loopStart, "wrapping host: exact Cycle boundaries");
            checkMeasurement (passes[1], "wrapping host");
        }
    }
    // Capture: playback starts mid-cycle; the first pass is partial, the next complete.
    {
        const auto passes = run (play (150000, 512, true, 2));
        expect (passes.size() >= 2 && ! passes[0].complete && passes[0].firstSample == 150000 && passes[1].complete,
                "mid-cycle start: partial first pass, then a complete one");
    }
    // Capture: playback starts before the Cycle area, as when Logic plays from earlier.
    {
        const auto passes = run (play (90000, 512, true, 1));
        expect (! passes.empty() && passes[0].firstSample == loopStart && passes[0].complete,
                "start before the Cycle: capture begins exactly at the Cycle start");
    }
    // Capture: the playhead jumps during a pass.
    {
        auto blocks = play (loopStart, 512, true, 1);
        blocks.insert (blocks.begin() + 20, Block { 150000, 512 });
        const auto passes = run (blocks);
        expect (! passes.empty() && passes[0].end == PassEnd::jumped && ! passes[0].complete,
                "moved playhead: pass ends as incomplete");
    }
    // Capture: Cycle off gives one free pass that ends on stop.
    {
        const auto passes = run (play (0, 512, true, 1, false));
        expect (passes.size() == 1 && passes[0].kind == PassKind::free && passes[0].end == PassEnd::stopped,
                "cycle off: one free pass ended by stop");
    }

    // Logic in the test project: 132 bpm, 44.1 kHz, Cycle beats 4 to 32, 2048-sample blocks that
    // wrap inside a block. Every complete pass must have the same boundaries.
    {
        const double sr = 44100.0, spb2 = sr * 60.0 / 132.0;
        const int64_t ls = (int64_t) std::llround (4.0 * spb2), le = (int64_t) std::llround (32.0 * spb2);
        Capture cap;
        std::vector<float> buf (2048, 0.25f);
        const float* ch[1] = { buf.data() };
        int64_t pos = 0;
        std::vector<PassResult> passes;
        for (int b = 0; b < 1500; ++b)
        {
            Transport t;
            t.playing = true; t.hasTime = true; t.timeInSamples = pos;
            t.hasPpq = true; t.ppq = (double) pos / spb2; t.bpm = 132.0;
            t.looping = true; t.hasLoop = true; t.loopStartPpq = 4.0; t.loopEndPpq = 32.0;
            PassResult res[2];
            const int n = cap.process (t, ch, 1, 2048, sr, false, res);
            for (int i = 0; i < n; ++i) passes.push_back (res[i]);
            pos += 2048;
            if (pos >= le) pos = ls + (pos - le);
        }
        bool same = passes.size() >= 4;
        for (const auto& p : passes)
            same = same && p.complete && p.firstSample == passes[0].firstSample && p.endSample == passes[0].endSample;
        expect (same, "Logic-like 132 bpm cycle: every pass has identical boundaries");
    }

    std::printf (failures ? "\n%d check(s) failed\n" : "\nAll checks passed\n", failures);
    return failures ? 1 : 0;
}
