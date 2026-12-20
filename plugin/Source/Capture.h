// Cycle-bounded capture driven by the host transport.
// Pure C++ with no JUCE dependency, so tests/spike_check.cpp can drive it with scripted transports.
// Runs on the audio thread: no allocation, no locks.
#pragma once

#include "Measure.h"
#include <cmath>
#include <cstdint>

namespace qualia
{

// What the host reported for one audio block.
struct Transport
{
    bool playing = false;
    bool hasTime = false;
    int64_t timeInSamples = 0;   // host timeline position of the block's first sample
    bool hasPpq = false;
    double ppq = 0.0;            // musical position of the block's first sample, in quarter notes
    double bpm = 0.0;
    bool looping = false;        // Cycle switched on
    bool hasLoop = false;
    double loopStartPpq = 0.0;
    double loopEndPpq = 0.0;
};

enum class PassKind : int { cycle = 0, free = 1 };

enum class PassEnd : int
{
    cycleEnd = 0,      // reached the end of the Cycle area
    cycleWrap = 1,     // the host jumped back to the Cycle start before the computed end
    stopped = 2,       // playback stopped
    jumped = 3,        // the playhead moved
    cycleChanged = 4   // the Cycle area was moved or switched off during the pass
};

inline const char* passEndName (PassEnd e)
{
    switch (e)
    {
        case PassEnd::cycleEnd:     return "cycle end";
        case PassEnd::cycleWrap:    return "cycle wrap";
        case PassEnd::stopped:      return "stopped";
        case PassEnd::jumped:       return "playhead moved";
        case PassEnd::cycleChanged: return "cycle changed";
    }
    return "unknown";
}

struct PassResult
{
    PassKind kind = PassKind::free;
    PassEnd end = PassEnd::stopped;
    int64_t firstSample = 0;      // first sample included
    int64_t endSample = 0;        // end sample excluded
    bool startedAtCycleStart = false;
    bool complete = false;        // whole Cycle area, from its start to its end, in one pass
    bool offline = false;         // any block in the pass was rendered offline (bounce)
    double loopStartPpq = 0.0, loopEndPpq = 0.0;
    double sampleRate = 0.0;
    int blocks = 0;
    Measurement m;
};

class Capture
{
public:
    // Counters about how the host delivers the Cycle boundary.
    int64_t cycleEndsAtBlockEdge = 0;   // the host split the block at the Cycle end
    int64_t cycleEndsInsideBlock = 0;   // the Cycle end fell inside a block

    // Feeds one block. Finished passes are written to out (at most 2 per block); returns how many.
    int process (const Transport& t, const float* const* channels, int numChannels, int numSamples,
                 double sampleRate, bool offline, PassResult* out) noexcept
    {
        int produced = 0;

        if (! t.playing || ! t.hasTime || sampleRate <= 0.0)
        {
            if (active)
                finish (PassEnd::stopped, false, out, produced);
            return produced;
        }

        const int64_t start = t.timeInSamples;
        const bool cycleOn = t.looping && t.hasLoop && t.hasPpq && t.bpm > 0.0 && t.loopEndPpq > t.loopStartPpq;
        const double samplesPerBeat = cycleOn ? 60.0 / t.bpm * sampleRate : 0.0;
        // The Cycle boundaries in samples are worked out once per Cycle setting, so every pass, and
        // every instance, gets the same first and end sample (rounding each block wobbled by one).
        if (cycleOn && ! (cache.valid && same (cache.startPpq, t.loopStartPpq) && same (cache.endPpq, t.loopEndPpq)
                          && same (cache.bpm, t.bpm) && same (cache.rate, sampleRate)))
        {
            cache.valid = true;
            cache.startPpq = t.loopStartPpq; cache.endPpq = t.loopEndPpq; cache.bpm = t.bpm; cache.rate = sampleRate;
            cache.start = start + (int64_t) std::llround ((t.loopStartPpq - t.ppq) * samplesPerBeat);
            cache.length = (int64_t) std::llround ((t.loopEndPpq - t.loopStartPpq) * samplesPerBeat);
        }
        if (cycleOn && std::llabs (start - cache.start) <= 1)
            cache.start = start;   // the host's own position at the Cycle start is exact
        const int64_t loopStart = cycleOn ? cache.start : 0;
        const int64_t loopEnd   = cycleOn ? cache.start + cache.length : 0;
        const bool atLoopStart = cycleOn && start == loopStart;

        if (active)
        {
            const bool sameCycle = cycleOn == (current.kind == PassKind::cycle)
                && (! cycleOn || (same (t.loopStartPpq, current.loopStartPpq) && same (t.loopEndPpq, current.loopEndPpq)));

            if (start != expectedNext)
            {
                if (current.kind == PassKind::cycle && atLoopStart && sameCycle)
                    finish (PassEnd::cycleWrap, current.startedAtCycleStart, out, produced);
                else
                    finish (PassEnd::jumped, false, out, produced);
            }
            else if (! sameCycle)
            {
                finish (PassEnd::cycleChanged, false, out, produced);
            }
        }

        int offset = 0;
        while (offset < numSamples)
        {
            const int64_t blockPos = start + offset;

            if (! active)
            {
                if (cycleOn && blockPos < loopStart && loopStart < start + numSamples)
                {
                    offset = (int) (loopStart - start);   // the Cycle starts inside this block
                    continue;
                }
                if (cycleOn && offset > 0)
                    begin (PassKind::cycle, loopStart, true, t, sampleRate, numChannels);   // host wrapped inside the block
                else if (cycleOn && blockPos >= loopStart && blockPos < loopEnd)
                    begin (PassKind::cycle, blockPos, atLoopStart, t, sampleRate, numChannels);
                else if (! cycleOn)
                    begin (PassKind::free, blockPos, false, t, sampleRate, numChannels);
                else
                    break;  // outside the Cycle area: nothing to capture
            }

            const int64_t passPos = current.firstSample + current.m.samples;
            int count = numSamples - offset;
            bool reachesEnd = false;

            if (current.kind == PassKind::cycle)
            {
                const int64_t left = loopEnd - passPos;
                if (left <= count)
                {
                    count = (int) (left > 0 ? left : 0);
                    reachesEnd = true;
                }
            }

            const float* ptrs[maxChannels] = {};
            for (int c = 0; c < numChannels && c < maxChannels; ++c)
                ptrs[c] = channels[c] + offset;
            current.m.add (ptrs, count);
            current.blocks += offset == 0 ? 1 : 0;
            current.offline = current.offline || offline;
            offset += count;

            if (reachesEnd)
            {
                if (offset == numSamples) ++cycleEndsAtBlockEdge;
                else                      ++cycleEndsInsideBlock;
                finish (PassEnd::cycleEnd, current.startedAtCycleStart, out, produced);
                if (offset < numSamples && produced >= 2)
                    break;
            }
        }

        // When the host wraps inside a block, the next block continues from the Cycle start.
        expectedNext = active ? current.firstSample + current.m.samples : start + numSamples;
        return produced;
    }

    bool isActive() const noexcept { return active; }
    const PassResult& currentPass() const noexcept { return current; }

private:
    void begin (PassKind kind, int64_t first, bool atStart, const Transport& t, double sr, int numChannels) noexcept
    {
        current = PassResult {};
        current.kind = kind;
        current.firstSample = first;
        current.startedAtCycleStart = atStart;
        current.loopStartPpq = kind == PassKind::cycle ? t.loopStartPpq : 0.0;
        current.loopEndPpq = kind == PassKind::cycle ? t.loopEndPpq : 0.0;
        current.sampleRate = sr;
        current.m.reset (numChannels);
        active = true;
    }

    void finish (PassEnd how, bool complete, PassResult* out, int& produced) noexcept
    {
        current.end = how;
        current.complete = complete;
        current.endSample = current.firstSample + current.m.samples;
        if (produced < 2 && current.m.samples > 0)
            out[produced++] = current;
        active = false;
    }

    struct CycleCache
    {
        bool valid = false;
        double startPpq = 0, endPpq = 0, bpm = 0, rate = 0;
        int64_t start = 0, length = 0;
    };

    bool active = false;
    int64_t expectedNext = 0;
    CycleCache cache;
    PassResult current;
};

} // namespace qualia
