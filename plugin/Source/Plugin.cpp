// Qualia native spike (implementation plan, first native phase).
// One Audio Unit for every track and Stereo Out. It passes audio through, joins the shared
// session, learns its track name, captures the Cycle area, measures peak and RMS, times a
// stand-in cross-track key, and writes what it found to a report file.
#include <juce_audio_utils/juce_audio_utils.h>
#include <unistd.h>
#include "Capture.h"
#include "Session.h"

using namespace qualia;

namespace
{
juce::String dbText (double value)
{
    const auto db = toDb (value);
    return db ? juce::String (*db, 2) + " dB" : juce::String ("silent");
}

juce::var dbVar (double value)
{
    const auto db = toDb (value);
    return db ? juce::var (std::round (*db * 1000.0) / 1000.0) : juce::var();
}

juce::File reportFolder()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("Application Support/Qualia/Spike");
}

bool looksLikeMain (const juce::String& name)
{
    return name.startsWithIgnoreCase ("Stereo Out") || name.equalsIgnoreCase ("Output")
        || name.startsWithIgnoreCase ("Master");
}
} // namespace

class Processor final : public juce::AudioProcessor, private juce::Timer
{
public:
    Processor()
        : AudioProcessor (BusesProperties()
              .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
              .withOutput ("Output", juce::AudioChannelSet::stereo(), true))
    {
        addParameter (gain = new juce::AudioParameterFloat (juce::ParameterID { "gain", 1 }, "Gain",
                                                            juce::NormalisableRange<float> (-12.0f, 12.0f, 0.01f), 0.0f,
                                                            juce::AudioParameterFloatAttributes().withLabel ("dB")));
        member.id = juce::Uuid().toDashedString();
        member.slot = session->join (&member);
        startTimerHz (2);
    }

    ~Processor() override
    {
        stopTimer();
        session->leave (&member);   // the last report stays as it was while the instance ran
    }

    const juce::String getName() const override { return "Qualia"; }

    void prepareToPlay (double sampleRate, int maximumBlockSize) override
    {
        rate.store (sampleRate);
        maxBlock.store (maximumBlockSize);
        smoothedGain.reset (sampleRate, 0.03);
        smoothedGain.setCurrentAndTargetValue (juce::Decibels::decibelsToGain (gain->get()));
    }

    void releaseResources() override {}

    bool isBusesLayoutSupported (const BusesLayout& l) const override
    {
        const auto out = l.getMainOutputChannelSet();
        return out == l.getMainInputChannelSet()
            && (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo());
    }

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        const int n = buffer.getNumSamples();
        const int channels = juce::jmin (buffer.getNumChannels(), getTotalNumInputChannels());
        const double sr = getSampleRate();
        const bool offline = isNonRealtime();

        Transport t;
        if (auto* head = getPlayHead())
        {
            if (const auto pos = head->getPosition())
            {
                t.playing = pos->getIsPlaying();
                t.looping = pos->getIsLooping();
                if (const auto s = pos->getTimeInSamples()) { t.hasTime = true; t.timeInSamples = *s; }
                if (const auto p = pos->getPpqPosition())   { t.hasPpq = true;  t.ppq = *p; }
                if (const auto b = pos->getBpm())             t.bpm = *b;
                if (const auto lp = pos->getLoopPoints())   { t.hasLoop = true; t.loopStartPpq = lp->ppqStart; t.loopEndPpq = lp->ppqEnd; }
            }
        }

        // Measure the input, before the gain stage.
        PassResult finished[2];
        const int count = capture.process (t, buffer.getArrayOfReadPointers(), channels, n, sr, offline, finished);
        for (int i = 0; i < count; ++i)
            pushPass (finished[i]);

        if (t.playing && t.hasTime)
            timeKey (t.timeInSamples, n, sr);

        // Pass-through, bit-exact at 0 dB.
        smoothedGain.setTargetValue (juce::Decibels::decibelsToGain (gain->get()));
        if (smoothedGain.isSmoothing())
        {
            for (int i = 0; i < n; ++i)
            {
                const float g = smoothedGain.getNextValue();
                for (int c = 0; c < buffer.getNumChannels(); ++c)
                    buffer.getWritePointer (c)[i] *= g;
            }
        }
        else if (smoothedGain.getTargetValue() != 1.0f)
        {
            buffer.applyGain (smoothedGain.getTargetValue());
        }

        // Transport snapshot for the window and the report.
        playing.store (t.playing);
        looping.store (t.looping);
        hasTime.store (t.hasTime);
        hasLoop.store (t.hasLoop);
        position.store (t.timeInSamples);
        bpm.store (t.bpm);
        loopStart.store (t.loopStartPpq);
        loopEnd.store (t.loopEndPpq);
        lastBlock.store (n);
        if (offline) offlineBlocks.fetch_add (1);
        else         realtimeBlocks.fetch_add (1);
        cycleEdge.store (capture.cycleEndsAtBlockEdge);
        cycleInside.store (capture.cycleEndsInsideBlock);
    }

    // Logic passes the track name through the AU context name, also after a rename.
    void updateTrackProperties (const TrackProperties& props) override
    {
        const juce::ScopedLock sl (session->lock);
        if (props.name)
        {
            member.trackName = *props.name;
            member.main = looksLikeMain (member.trackName);
        }
        ++nameUpdates;
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return "Default"; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& dest) override
    {
        juce::XmlElement xml ("QualiaSpike");
        {
            const juce::ScopedLock sl (session->lock);
            xml.setAttribute ("id", member.id);
            xml.setAttribute ("trackName", member.trackName);
        }
        xml.setAttribute ("gain", (double) gain->get());
        xml.setAttribute ("savedAt", juce::Time::getCurrentTime().toISO8601 (true));
        ++saves;
        copyXmlToBinary (xml, dest);
    }

    void setStateInformation (const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary (data, size); xml != nullptr && xml->hasTagName ("QualiaSpike"))
        {
            const auto oldId = [this] { const juce::ScopedLock sl (session->lock); return member.id; }();
            {
                // A copied plug-in (Option-drag, copy and paste, channel strip settings) carries the
                // same saved id. Keep the saved id only if no other instance already uses it.
                const juce::ScopedLock sl (session->lock);
                const auto saved = xml->getStringAttribute ("id", member.id);
                const bool taken = std::any_of (session->members.begin(), session->members.end(),
                                                [&] (const Member* m) { return m != &member && m->id == saved; });
                if (! taken)
                    member.id = saved;
                else
                    ++duplicateIds;
            }
            if (oldId != member.id)
                reportFolder().getChildFile ("instances").getChildFile (oldId + ".json").deleteFile();
            gain->setValueNotifyingHost (gain->convertTo0to1 ((float) xml->getDoubleAttribute ("gain", 0.0)));
            restoredFrom = xml->getStringAttribute ("savedAt");
            restoredTrackName = xml->getStringAttribute ("trackName");
        }
    }

    // Called from the window: a change the plug-in makes itself, announced to Logic as a gesture.
    void nudgeGain (float db)
    {
        const float target = juce::jlimit (-12.0f, 12.0f, gain->get() + db);
        gain->beginChangeGesture();
        gain->setValueNotifyingHost (gain->convertTo0to1 (target));
        gain->endChangeGesture();
        ++pluginChanges;
    }

    void resetTiming()
    {
        keyReady.store (0); keyLate.store (0); keyStale.store (0); keyChecks.store (0);
        keyMaxLate.store (0); keyMaxLead.store (0);
    }

    struct View
    {
        juce::String id, trackName, restoredFrom, restoredTrackName, reportPath, sessionAddress;
        bool main = false;
        int pid = 0, sessionMembers = 0;
        juce::StringArray others;
        std::vector<PassResult> passes;
    };

    View view() const
    {
        View v;
        {
            const juce::ScopedLock sl (session->lock);
            v.id = member.id;
            v.trackName = member.trackName;
            v.main = member.main;
            v.sessionMembers = (int) session->members.size();
            for (auto* m : session->members)
                if (m != &member)
                    v.others.add ((m->trackName.isEmpty() ? juce::String ("(no name yet)") : m->trackName)
                                  + (m->main ? " [main]" : ""));
        }
        v.restoredFrom = restoredFrom;
        v.restoredTrackName = restoredTrackName;
        v.reportPath = reportPath;
        v.pid = (int) getpid();
        v.sessionAddress = juce::String::toHexString ((juce::pointer_sized_int) &session.getObject());
        v.passes = passes;
        return v;
    }

    juce::AudioParameterFloat* gain = nullptr;
    std::atomic<bool> playing { false }, looping { false }, hasTime { false }, hasLoop { false };
    std::atomic<int64_t> position { 0 }, offlineBlocks { 0 }, realtimeBlocks { 0 }, cycleEdge { 0 }, cycleInside { 0 };
    std::atomic<double> bpm { 0 }, loopStart { 0 }, loopEnd { 0 }, rate { 0 };
    std::atomic<int> lastBlock { 0 }, maxBlock { 0 };
    std::atomic<int64_t> keyReady { 0 }, keyLate { 0 }, keyStale { 0 }, keyChecks { 0 }, keyMaxLate { 0 }, keyMaxLead { 0 };
    std::atomic<int> nameUpdates { 0 }, pluginChanges { 0 }, saves { 0 }, duplicateIds { 0 };

private:
    // Would a key published by each other track already cover this block? Compares the host
    // position where the other track's newest block ends with where this block ends.
    void timeKey (int64_t start, int n, double sr)
    {
        const int64_t myEnd = start + n;
        const int64_t staleLimit = (int64_t) (2.0 * sr);
        for (int i = 0; i < Session::maxSlots; ++i)
        {
            if (i == member.slot || session->slots[i].owner.load (std::memory_order_relaxed) == 0)
                continue;
            const int64_t theirs = session->slots[i].publishedEnd.load (std::memory_order_acquire);
            if (theirs == std::numeric_limits<int64_t>::min())
                continue;
            const int64_t diff = theirs - myEnd;
            keyChecks.fetch_add (1, std::memory_order_relaxed);
            if (std::llabs (diff) > staleLimit)          keyStale.fetch_add (1, std::memory_order_relaxed);
            else if (diff >= 0) { keyReady.fetch_add (1, std::memory_order_relaxed); if (diff > keyMaxLead.load()) keyMaxLead.store (diff); }
            else                { keyLate.fetch_add (1, std::memory_order_relaxed);  if (-diff > keyMaxLate.load()) keyMaxLate.store (-diff); }
        }
        if (member.slot >= 0)
            session->slots[member.slot].publishedEnd.store (myEnd, std::memory_order_release);
    }

    void pushPass (const PassResult& r)
    {
        int start1, size1, start2, size2;
        passFifo.prepareToWrite (1, start1, size1, start2, size2);
        if (size1 > 0)      passRing[(size_t) start1] = r;
        else if (size2 > 0) passRing[(size_t) start2] = r;
        passFifo.finishedWrite (size1 + size2);
    }

    void timerCallback() override
    {
        int start1, size1, start2, size2;
        const int ready = passFifo.getNumReady();
        passFifo.prepareToRead (ready, start1, size1, start2, size2);
        for (int i = 0; i < size1; ++i) passes.push_back (passRing[(size_t) (start1 + i)]);
        for (int i = 0; i < size2; ++i) passes.push_back (passRing[(size_t) (start2 + i)]);
        passFifo.finishedRead (size1 + size2);
        while (passes.size() > 20)
            passes.erase (passes.begin());
        writeReport();
    }

    static juce::var passVar (const PassResult& p)
    {
        auto* o = new juce::DynamicObject();
        o->setProperty ("kind", p.kind == PassKind::cycle ? "cycle" : "free");
        o->setProperty ("end", passEndName (p.end));
        o->setProperty ("complete", p.complete);
        o->setProperty ("startedAtCycleStart", p.startedAtCycleStart);
        o->setProperty ("offline", p.offline);
        o->setProperty ("firstSample", (juce::int64) p.firstSample);
        o->setProperty ("endSample", (juce::int64) p.endSample);
        o->setProperty ("samples", (juce::int64) p.m.samples);
        o->setProperty ("seconds", p.sampleRate > 0 ? (double) p.m.samples / p.sampleRate : 0.0);
        o->setProperty ("loopStartPpq", p.loopStartPpq);
        o->setProperty ("loopEndPpq", p.loopEndPpq);
        o->setProperty ("blocks", p.blocks);
        o->setProperty ("peakDb", dbVar (p.m.peak()));
        juce::Array<juce::var> chans;
        for (int c = 0; c < p.m.channelCount; ++c)
        {
            auto* ch = new juce::DynamicObject();
            ch->setProperty ("peakDb", dbVar (p.m.channels[c].peak));
            ch->setProperty ("rmsDb", dbVar (p.m.channels[c].rms (p.m.samples)));
            ch->setProperty ("fullScaleSamples", (juce::int64) p.m.channels[c].fullScaleSamples);
            ch->setProperty ("repeatedFullScaleRuns", (juce::int64) p.m.channels[c].repeatedFullScaleRuns);
            chans.add (juce::var (ch));
        }
        o->setProperty ("channels", chans);
        return juce::var (o);
    }

    void writeReport()
    {
        const auto v = view();
        auto* o = new juce::DynamicObject();
        o->setProperty ("measureVersion", measureVersion);
        o->setProperty ("id", v.id);
        o->setProperty ("trackName", v.trackName);
        o->setProperty ("main", v.main);
        o->setProperty ("pid", v.pid);
        o->setProperty ("hostProcess", juce::File::getSpecialLocation (juce::File::hostApplicationPath).getFileName());
        o->setProperty ("host", juce::PluginHostType().getHostDescription());
        o->setProperty ("session", v.sessionAddress);
        o->setProperty ("sessionMembers", v.sessionMembers);
        o->setProperty ("otherMembers", v.others);
        o->setProperty ("updatedAt", juce::Time::getCurrentTime().toISO8601 (true));
        o->setProperty ("restoredFromSave", v.restoredFrom);
        o->setProperty ("restoredTrackName", v.restoredTrackName);
        o->setProperty ("nameUpdates", nameUpdates.load());
        o->setProperty ("saves", saves.load());
        o->setProperty ("copiedFromAnotherInstance", duplicateIds.load() > 0);
        o->setProperty ("gainDb", std::round ((double) gain->get() * 1000.0) / 1000.0);
        o->setProperty ("pluginGainChanges", pluginChanges.load());
        o->setProperty ("sampleRate", rate.load());
        o->setProperty ("maxBlock", maxBlock.load());
        o->setProperty ("lastBlock", lastBlock.load());
        o->setProperty ("realtimeBlocks", (juce::int64) realtimeBlocks.load());
        o->setProperty ("offlineBlocks", (juce::int64) offlineBlocks.load());
        o->setProperty ("playing", playing.load());
        o->setProperty ("hasTime", hasTime.load());
        o->setProperty ("cycleOn", looping.load());
        o->setProperty ("hasLoopPoints", hasLoop.load());
        o->setProperty ("loopStartPpq", loopStart.load());
        o->setProperty ("loopEndPpq", loopEnd.load());
        o->setProperty ("bpm", bpm.load());
        o->setProperty ("positionSamples", (juce::int64) position.load());
        o->setProperty ("cycleEndsAtBlockEdge", (juce::int64) cycleEdge.load());
        o->setProperty ("cycleEndsInsideBlock", (juce::int64) cycleInside.load());
        auto* key = new juce::DynamicObject();
        key->setProperty ("checks", (juce::int64) keyChecks.load());
        key->setProperty ("ready", (juce::int64) keyReady.load());
        key->setProperty ("late", (juce::int64) keyLate.load());
        key->setProperty ("stale", (juce::int64) keyStale.load());
        key->setProperty ("maxLateSamples", (juce::int64) keyMaxLate.load());
        key->setProperty ("maxLeadSamples", (juce::int64) keyMaxLead.load());
        o->setProperty ("keyTiming", juce::var (key));
        juce::Array<juce::var> list;
        for (const auto& p : v.passes)
            list.add (passVar (p));
        o->setProperty ("passes", list);

        const auto json = juce::JSON::toString (juce::var (o));
        if (json == lastJson)
            return;
        lastJson = json;

        auto file = reportFolder().getChildFile ("instances").getChildFile (v.id + ".json");
        if (file.getParentDirectory().createDirectory() && file.replaceWithText (json))
        {
            reportPath = file.getFullPathName();
            return;
        }
        auto fallback = juce::File::getSpecialLocation (juce::File::tempDirectory)
            .getChildFile ("QualiaSpike").getChildFile (v.id + ".json");
        if (fallback.getParentDirectory().createDirectory() && fallback.replaceWithText (json))
            reportPath = fallback.getFullPathName();
        else
            reportPath = "could not write a report";
    }

    juce::SharedResourcePointer<Session> session;
    Member member;
    Capture capture;
    juce::SmoothedValue<float> smoothedGain { 1.0f };
    juce::AbstractFifo passFifo { 32 };
    std::array<PassResult, 32> passRing;
    std::vector<PassResult> passes;   // message thread
    juce::String restoredFrom, restoredTrackName, reportPath, lastJson;
};

//==============================================================================
class Editor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit Editor (Processor& p) : AudioProcessorEditor (p), proc (p)
    {
        for (auto* b : { &nudge, &reset, &resetTiming, &openFolder })
            addAndMakeVisible (*b);
        nudge.onClick = [this] { proc.nudgeGain (1.0f); };
        reset.onClick = [this] { proc.nudgeGain (-proc.gain->get()); };
        resetTiming.onClick = [this] { proc.resetTiming(); };
        openFolder.onClick = [] { auto f = reportFolder(); f.createDirectory(); f.revealToUser(); };
        setSize (560, 520);
        startTimerHz (8);
    }

    void resized() override
    {
        auto row = getLocalBounds().removeFromBottom (44).reduced (10, 8);
        const int w = row.getWidth() / 4;
        nudge.setBounds (row.removeFromLeft (w).reduced (3, 0));
        reset.setBounds (row.removeFromLeft (w).reduced (3, 0));
        resetTiming.setBounds (row.removeFromLeft (w).reduced (3, 0));
        openFolder.setBounds (row.reduced (3, 0));
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff17131f));
        auto area = getLocalBounds().reduced (16, 12).withTrimmedBottom (40);

        const auto v = proc.view();
        g.setColour (juce::Colour (0xffb58cff));
        g.setFont (juce::FontOptions (22.0f, juce::Font::bold));
        g.drawText ("Qualia  " + juce::String (v.main ? "main (Stereo Out)" : "track"), area.removeFromTop (30),
                    juce::Justification::left);

        juce::StringArray lines;
        lines.add ("Track: " + (v.trackName.isEmpty() ? juce::String ("(Logic has not sent a name)") : v.trackName)
                   + "   name updates: " + juce::String (proc.nameUpdates.load()));
        lines.add ("Session: " + juce::String (v.sessionMembers) + " Qualia in this process (pid "
                   + juce::String (v.pid) + ", session " + v.sessionAddress + ")");
        lines.add ("Others: " + (v.others.isEmpty() ? juce::String ("none") : v.others.joinIntoString (", ")));
        lines.add ("Project: " + (v.restoredFrom.isEmpty() ? juce::String ("new instance, not reopened")
                                                           : "reopened, saved " + v.restoredFrom));
        lines.add ("");
        const double sr = proc.rate.load();
        lines.add ("Host: " + juce::String (sr, 0) + " Hz, block " + juce::String (proc.lastBlock.load())
                   + " of " + juce::String (proc.maxBlock.load()) + ", " + (proc.playing.load() ? "playing" : "stopped")
                   + (proc.offlineBlocks.load() > 0 ? ", has bounced offline" : ""));
        lines.add ("Cycle: " + juce::String (proc.looping.load() ? "on" : "off")
                   + (proc.hasLoop.load() ? ", beats " + juce::String (proc.loopStart.load(), 2) + " to "
                                            + juce::String (proc.loopEnd.load(), 2) : juce::String (", no loop points"))
                   + ", " + juce::String (proc.bpm.load(), 2) + " bpm"
                   + (proc.hasTime.load() ? ", at sample " + juce::String (proc.position.load()) : ", no position"));
        lines.add ("Cycle end: " + juce::String (proc.cycleEdge.load()) + " at a block edge, "
                   + juce::String (proc.cycleInside.load()) + " inside a block");
        lines.add ("Key timing: " + juce::String (proc.keyReady.load()) + " in time, " + juce::String (proc.keyLate.load())
                   + " late (worst " + juce::String (proc.keyMaxLate.load()) + " samples), "
                   + juce::String (proc.keyStale.load()) + " stale");
        lines.add ("Gain: " + juce::String (std::abs (proc.gain->get()) < 0.005f ? 0.0f : proc.gain->get(), 2) + " dB, changed by Qualia "
                   + juce::String (proc.pluginChanges.load()) + " times");
        lines.add ("");

        if (v.passes.empty())
            lines.add ("Last pass: none yet. Turn on Cycle and play.");
        else
        {
            const auto& p = v.passes.back();
            const double s = p.sampleRate > 0 ? p.sampleRate : 1.0;
            lines.add ("Last pass: " + juce::String (p.complete ? "complete cycle" : (p.kind == PassKind::cycle ? "partial cycle" : "free play"))
                       + ", ended by " + passEndName (p.end) + (p.offline ? ", offline" : ""));
            lines.add ("  " + juce::String ((double) p.firstSample / s, 3) + " s to " + juce::String ((double) p.endSample / s, 3)
                       + " s (" + juce::String (p.m.samples) + " samples)");
            for (int c = 0; c < p.m.channelCount; ++c)
                lines.add ("  " + juce::String (p.m.channelCount == 1 ? "Mono" : (c == 0 ? "Left" : "Right"))
                           + ": peak " + dbText (p.m.channels[c].peak) + ", RMS " + dbText (p.m.channels[c].rms (p.m.samples)));
            lines.add ("  " + juce::String ((int) v.passes.size()) + " passes kept");
        }
        lines.add ("");
        lines.add ("Report: " + (v.reportPath.isEmpty() ? juce::String ("not written yet") : v.reportPath));

        g.setColour (juce::Colours::white);
        g.setFont (juce::FontOptions (13.5f));
        for (const auto& line : lines)
            g.drawFittedText (line, area.removeFromTop (lines.size() > 20 ? 18 : 20), juce::Justification::left, 1);
    }

private:
    void timerCallback() override { repaint(); }

    Processor& proc;
    juce::TextButton nudge { "Gain +1 dB" }, reset { "Gain to 0" }, resetTiming { "Reset timing" }, openFolder { "Show reports" };
};

juce::AudioProcessorEditor* Processor::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
