// The shared session: one object for every Qualia instance in the same process.
// Phase 2 question: do all instances of a Logic project join it? Each instance reports
// the process id and this object's address, so separate processes show up as separate sessions.
#pragma once

#include <juce_core/juce_core.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <vector>
#include "Analysis.h"

namespace qualia
{

// What an instance publishes about itself. Owned by the instance; read by others under Session::lock.
struct Member
{
    juce::String id;
    juce::String trackName;
    bool main = false;
    int slot = -1;
    // Message thread only: sets one of this instance's parameters to a real (not normalised)
    // value and returns the value it had. Used to apply and undo the agent's change sets.
    std::function<bool (const juce::String& param, float value, float& previous)> setParameter;
    // Message thread only: type a name for this track, and make it findable in Logic (its output is
    // muted for a few seconds with three short beeps, so its meter and sound give it away).
    std::function<void (const juce::String& name)> rename;
    std::function<void()> identify;
};

// One cross-track key slot per instance. After each block the audio thread writes its level,
// broadband and in six bands (levels, not audio), then the host position where that block ends.
// A reader checks the position to see whether the key is current for its own block.
struct KeySlot
{
    std::atomic<uint32_t> owner { 0 };
    std::atomic<float> broadDb { -120.0f };
    std::atomic<float> bandDb[6] = { -120.0f, -120.0f, -120.0f, -120.0f, -120.0f, -120.0f };
    std::atomic<int64_t> publishedEnd { std::numeric_limits<int64_t>::min() };
};

// Audio handed from an instance's audio thread to the shared analysis thread: fixed-size chunks
// in a lock-free single-producer, single-consumer ring. A full ring drops audio and counts it.
struct Chunk
{
    static constexpr int capacity = 512;
    int64_t start = 0;
    int samples = 0;
    float data[2][capacity] {};
};

class AnalysisSink
{
public:
    explicit AnalysisSink (Member& m) : member (m) {}

    // Message thread (prepareToPlay). Takes the session lock so the analysis thread is not inside.
    void prepare (double rate, int numChannels, juce::CriticalSection& sessionLock)
    {
        const juce::ScopedLock sl (sessionLock);
        sampleRate = rate;
        channels = juce::jlimit (1, 2, numChannels);
        analyzer.prepare (rate, channels);
        fifo.reset();
        expected = INT64_MIN;
        const juce::ScopedLock fl (framesLock);
        runs.clear();
        ++runNumber;
    }

    // Audio thread.
    // When the host renders offline (a bounce, faster than real time) there is no deadline, so a
    // full ring waits for the analysis thread instead of dropping audio.
    void push (int64_t start, const float* const* data, int numChannels, int n, bool offline) noexcept
    {
        for (int offset = 0; offset < n; offset += Chunk::capacity)
        {
            const int len = juce::jmin (Chunk::capacity, n - offset);
            int s1, z1, s2, z2;
            for (int tries = 0; offline && fifo.getFreeSpace() == 0 && tries < 5000; ++tries)
                juce::Thread::sleep (1);
            fifo.prepareToWrite (1, s1, z1, s2, z2);
            if (z1 + z2 == 0) { dropped.fetch_add (len, std::memory_order_relaxed); continue; }
            auto& c = ring[(size_t) (z1 > 0 ? s1 : s2)];
            c.start = start + offset;
            c.samples = len;
            for (int ch = 0; ch < 2; ++ch)
                std::memcpy (c.data[ch], data[juce::jmin (ch, numChannels - 1)] + offset, sizeof (float) * (size_t) len);
            fifo.finishedWrite (1);
        }
    }

    // Analysis thread, under the session lock.
    void drain (double nowMs)
    {
        std::vector<analysis::Frame> out;
        int s1, z1, s2, z2;
        const int ready = fifo.getNumReady();
        fifo.prepareToRead (ready, s1, z1, s2, z2);
        // Each stretch of continuous playback is one "run": a Cycle wrap, a jump or a stop
        // starts a new one. Frames are kept per run, so the frames of a finished Cycle pass are
        // not overwritten by the next time round.
        auto store = [&]
        {
            if (out.empty()) return;
            const juce::ScopedLock fl (framesLock);
            auto& run = runs[runNumber];
            for (auto& f : out) run[f.index] = f;
            while (run.size() > 12000) run.erase (run.begin());   // about 20 minutes
            while (runs.size() > 6) runs.erase (runs.begin());
            out.clear();
        };
        auto feed = [&] (int from, int count)
        {
            for (int i = from; i < from + count; ++i)
            {
                const auto& c = ring[(size_t) i];
                if (c.start != expected && expected != INT64_MIN)
                {
                    analyzer.flush (out);
                    store();
                    ++runNumber;
                }
                const float* ptr[2] = { c.data[0], c.data[1] };
                analyzer.feed (c.start, ptr, c.samples, out);
                expected = c.start + c.samples;
            }
        };
        feed (s1, z1); feed (s2, z2);
        fifo.finishedRead (z1 + z2);
        if (z1 + z2 > 0) lastAudioMs = nowMs;
        else if (nowMs - lastAudioMs > 250.0 && expected != INT64_MIN)
        {
            analyzer.flush (out);   // playback stopped: close the last frame and the run
            store();
            ++runNumber;
            expected = INT64_MIN;
        }
        store();
    }

    // Any thread: the frames in [first, last] from the most recent finished run (it is over, or
    // has already moved past last) that covers nearly all of that range. A short run, such as
    // the start of a pass that was stopped, is used only when no run covers more of it.
    std::vector<analysis::Frame> framesBetween (int64_t first, int64_t last) const
    {
        const juce::ScopedLock fl (framesLock);
        const auto wanted = (size_t) (last - first + 1);
        const std::map<int64_t, analysis::Frame>* best = nullptr;
        size_t bestCount = 0;
        for (auto r = runs.rbegin(); r != runs.rend(); ++r)
        {
            const auto& run = r->second;
            if (run.empty()) continue;
            if (! (r->first < runNumber || run.rbegin()->first > last)) continue;   // still filling this range
            size_t count = 0;
            for (auto it = run.lower_bound (first); it != run.end() && it->first <= last; ++it) ++count;
            if (count * 10 >= wanted * 9) { best = &run; break; }   // most recent run covering 90%
            if (count > bestCount) { bestCount = count; best = &run; }
        }
        std::vector<analysis::Frame> v;
        if (best != nullptr)
            for (auto it = best->lower_bound (first); it != best->end() && it->first <= last; ++it)
                v.push_back (it->second);
        return v;
    }

    int64_t frameLength() const { return analyzer.getFrameLength(); }

    Member& member;
    std::atomic<int64_t> dropped { 0 };

private:
    juce::AbstractFifo fifo { 256 };
    std::array<Chunk, 256> ring;   // about 2.7 s at 48 kHz
    analysis::FrameAnalyzer analyzer;
    double sampleRate = 48000.0, lastAudioMs = 0.0;
    int channels = 2;
    juce::CriticalSection framesLock;
    std::map<int64_t, std::map<int64_t, analysis::Frame>> runs;   // run number -> frames by index
    int64_t runNumber = 0, expected = INT64_MIN;
};

class Session
{
public:
    static constexpr int maxSlots = 256;

    Session() : createdAt (juce::Time::getCurrentTime()) { worker.startThread (juce::Thread::Priority::low); }
    ~Session() { worker.stopThread (2000); }

    // The Stereo Out instance, which owns the one coach conversation for the whole project; every
    // instance's Coach tab talks through it. Guarded by lock; message thread only to use.
    void* coachHost = nullptr;

    void addSink (AnalysisSink* s)    { const juce::ScopedLock sl (lock); sinks.push_back (s); }
    void removeSink (AnalysisSink* s) { const juce::ScopedLock sl (lock); sinks.erase (std::remove (sinks.begin(), sinks.end(), s), sinks.end()); }

    int join (Member* m)
    {
        const juce::ScopedLock sl (lock);
        members.push_back (m);
        for (int i = 0; i < maxSlots; ++i)
        {
            uint32_t expected = 0;
            if (slots[i].owner.compare_exchange_strong (expected, (uint32_t) (i + 1)))
            {
                slots[i].publishedEnd.store (std::numeric_limits<int64_t>::min());
                return i;
            }
        }
        return -1;
    }

    void leave (Member* m)
    {
        const juce::ScopedLock sl (lock);
        members.erase (std::remove (members.begin(), members.end(), m), members.end());
        if (m->slot >= 0)
            slots[m->slot].owner.store (0);
    }

    juce::CriticalSection lock;
    std::vector<Member*> members;   // guarded by lock
    std::vector<AnalysisSink*> sinks;   // guarded by lock
    KeySlot slots[maxSlots];
    const juce::Time createdAt;

private:
    // The one analysis thread for every instance in the process. It never touches audio threads.
    struct Worker final : juce::Thread
    {
        explicit Worker (Session& s) : Thread ("Qualia analysis"), session (s) {}
        void run() override
        {
            while (! threadShouldExit())
            {
                {
                    const juce::ScopedLock sl (session.lock);
                    const double now = juce::Time::getMillisecondCounterHiRes();
                    for (auto* s : session.sinks)
                        s->drain (now);
                }
                wait (10);
            }
        }
        Session& session;
    };
    Worker worker { *this };
};

} // namespace qualia
