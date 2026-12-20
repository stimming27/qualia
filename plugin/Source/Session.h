// The shared session: one object for every Qualia instance in the same process.
// Phase 2 question: do all instances of a Logic project join it? Each instance reports
// the process id and this object's address, so separate processes show up as separate sessions.
#pragma once

#include <juce_core/juce_core.h>
#include <atomic>
#include <cstdint>
#include <vector>

namespace qualia
{

// What an instance publishes about itself. Owned by the instance; read by others under Session::lock.
struct Member
{
    juce::String id;
    juce::String trackName;
    bool main = false;
    int slot = -1;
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

class Session
{
public:
    static constexpr int maxSlots = 256;

    Session() : createdAt (juce::Time::getCurrentTime()) {}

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
    KeySlot slots[maxSlots];
    const juce::Time createdAt;
};

} // namespace qualia
