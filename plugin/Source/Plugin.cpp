// Qualia: one Audio Unit for every track and Stereo Out.
// Phase 2 (host spike): joins the shared session, learns its track name, captures the Cycle
// area, measures peak and RMS, and writes what it found to a report file.
// Phase 3 (track processor): gain, pan, width, six-band EQ with dynamic and keyed bands,
// de-esser, compressor and a ducker keyed from another track through the session.
#include <juce_audio_utils/juce_audio_utils.h>
#include <unistd.h>
#include "Capture.h"
#include "Session.h"
#include "Params.h"
#include "MixAnalysis.h"
#include "Coach.h"
#include <BinaryData.h>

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
        member.id = juce::Uuid().toDashedString();
        member.setParameter = [this] (const juce::String& param, float value, float& previous)
        {
            auto* p = dynamic_cast<juce::RangedAudioParameter*> (apvts.getParameter (param));
            if (p == nullptr) return false;
            const auto& range = p->getNormalisableRange();
            previous = range.convertFrom0to1 (p->getValue());
            p->beginChangeGesture();
            p->setValueNotifyingHost (range.convertTo0to1 (range.snapToLegalValue (value)));
            p->endChangeGesture();
            return true;
        };
        member.rename = [this] (const juce::String& n) { setUserName (n); };
        member.identify = [this] { identifyLeft.store ((int) (3.0 * juce::jmax (8000.0, rate.load()))); };
        member.slot = session->join (&member);
        session->addSink (&sink);
        startTimerHz (2);
    }

    ~Processor() override
    {
        stopTimer();
        analysisPool.removeAllJobs (true, 10000);
        member.setParameter = nullptr;
        member.rename = nullptr;
        member.identify = nullptr;
        { const juce::ScopedLock sl (session->lock); if (session->coachHost == this) session->coachHost = nullptr; }
        session->removeSink (&sink);
        session->leave (&member);   // the last report stays as it was while the instance ran
    }

    const juce::String getName() const override { return "Qualia"; }

    void prepareToPlay (double sampleRate, int maximumBlockSize) override
    {
        rate.store (sampleRate);
        maxBlock.store (maximumBlockSize);
        dsp.prepare (sampleRate, juce::jmax (1, getTotalNumInputChannels()));
        sink.prepare (sampleRate, juce::jmax (1, getTotalNumInputChannels()), session->lock);
        setLatencySamples (dsp.latencySamples());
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
        const auto ticks0 = juce::Time::getHighResolutionTicks();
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

        // Measure the input, before the processor.
        PassResult finished[2];
        const int count = capture.process (t, buffer.getArrayOfReadPointers(), channels, n, sr, offline, finished);
        for (int i = 0; i < count; ++i)
            pushPass (finished[i]);

        const bool rolling = t.playing && t.hasTime;
        if (rolling)
            timeKey (t.timeInSamples, n, sr);

        // The track processor. At default settings it is bit-exact pass-through.
        const KeyInput key = rolling ? readKey (t.timeInSamples, n) : KeyInput {};
        KeyOutput keyOut;
        Meters m;
        dsp.process (buffer.getArrayOfWritePointers(), channels, n, bindings.read(), key, keyOut, m);
        // Hand the processed audio to the analysis thread, stamped with its host position.
        if (rolling && channels > 0)
            sink.push (t.timeInSamples, buffer.getArrayOfReadPointers(), channels, n, isNonRealtime());
        if (rolling && member.slot >= 0)
        {
            auto& slot = session->slots[member.slot];
            slot.broadDb.store (keyOut.broadDb, std::memory_order_relaxed);
            for (int b = 0; b < numKeyBands; ++b)
                slot.bandDb[b].store (keyOut.bandDb[b], std::memory_order_relaxed);
            slot.publishedEnd.store (t.timeInSamples + n, std::memory_order_release);
        }
        // Find this track: 3 s of silence with three soft 1 kHz beeps on its output.
        if (int left = identifyLeft.load (std::memory_order_relaxed); left > 0)
        {
            const double fsr = sr > 0 ? sr : 48000.0;
            const int total = (int) (3.0 * fsr);
            for (int i = 0; i < n && left > 0; ++i, --left)
            {
                const int k = total - left;
                const double tSec = k / fsr, inBeep = std::fmod (tSec, 1.0);
                const float v = inBeep < 0.25 ? (float) (0.1 * std::sin (2.0 * juce::MathConstants<double>::pi * 1000.0 * tSec)) : 0.0f;
                for (int c = 0; c < buffer.getNumChannels(); ++c) buffer.setSample (c, i, v);
            }
            identifyLeft.store (left, std::memory_order_relaxed);
        }
        keyValid.store (key.valid);
        compGr.store (m.compReductionDb); duckGr.store (m.duckReductionDb); deEssGr.store (m.deEsserReductionDb);
        for (int b = 0; b < 5; ++b) bandGr[b].store (m.bandReductionDb[b]);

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

        // Processing time as a share of the block's duration.
        const double used = juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - ticks0);
        const double share = sr > 0 && n > 0 ? used / (n / sr) * 100.0 : 0.0;
        cpuAvg.store (cpuAvg.load() * 0.99 + share * 0.01);
        if (share > cpuMax.load()) cpuMax.store (share);
    }

    // Logic passes the track name through the AU context name, also after a rename.
    void updateTrackProperties (const TrackProperties& props) override
    {
        {
            const juce::ScopedLock sl (session->lock);
            if (props.name)
                hostName = *props.name;
        }
        ++nameUpdates;
        applyName();
    }

    // Logic does not send a name to every instance (often copies on mono tracks). The name used is
    // the one from Logic; otherwise one typed in the Session tab; otherwise the one saved last time.
    void applyName()
    {
        const juce::ScopedLock sl (session->lock);
        juce::String name = hostName.isNotEmpty() ? hostName : userName.isNotEmpty() ? userName : restoredTrackName;
        nameSource = hostName.isNotEmpty() ? "logic" : userName.isNotEmpty() ? "typed" : restoredTrackName.isNotEmpty() ? "saved" : "none";
        member.trackName = name;
        member.main = looksLikeMain (name);
    }

    void setUserName (const juce::String& n) { { const juce::ScopedLock sl (session->lock); userName = n.trim(); } applyName(); }
    juce::String getUserName() const { const juce::ScopedLock sl (session->lock); return userName; }
    juce::String getNameSource() const { const juce::ScopedLock sl (session->lock); return nameSource; }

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
            xml.setAttribute ("lastTab", lastTab);
            xml.setAttribute ("userName", userName);
        }
        xml.setAttribute ("keySource", keySource);
        if (latestAnalysisJson.isNotEmpty())
            xml.createNewChildElement ("LastAnalysis")->addTextElement (latestAnalysisJson);
        if (! coach.lines.empty() || ! coach.sets.empty())
            xml.createNewChildElement ("Coach")->addTextElement (juce::JSON::toString (coach.toVar(), true));
        xml.addChildElement (apvts.copyState().createXml().release());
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
            if (auto* tree = xml->getChildByName (apvts.state.getType()))
                apvts.replaceState (juce::ValueTree::fromXml (*tree));
            setKeySource (xml->getStringAttribute ("keySource"));
            if (auto* saved = xml->getChildByName ("Coach"))
                coach.fromVar (juce::JSON::parse (saved->getAllSubText()));
            else if (coachBackup().existsAsFile())
                coach.fromVar (juce::JSON::parse (coachBackup().loadFileAsString()));
            if (auto* last = xml->getChildByName ("LastAnalysis"))
            {
                latestAnalysisJson = last->getAllSubText();
                const auto parsed = juce::JSON::parse (latestAnalysisJson);
                if (parsed.isObject())
                {
                    analyses.clear();
                    analyses.push_back (json::fromVar (parsed));
                    analysisRestored = true;
                }
            }
            restoredFrom = xml->getStringAttribute ("savedAt");
            restoredTrackName = xml->getStringAttribute ("trackName");
            lastTab = xml->getIntAttribute ("lastTab", 0);
            {
                const juce::ScopedLock sl (session->lock);
                userName = xml->getStringAttribute ("userName");
            }
            applyName();
        }
    }

    // The track whose key drives this track's keyed bands and ducker, by instance id.
    void setKeySource (const juce::String& id)
    {
        keySource = id;
        resolveKeySource();
    }

    juce::String getKeySource() const { return keySource; }

    // Session members other than this one, as (id, track name).
    std::vector<std::pair<juce::String, juce::String>> otherMembers() const
    {
        std::vector<std::pair<juce::String, juce::String>> list;
        const juce::ScopedLock sl (session->lock);
        for (auto* other : session->members)
            if (other != &member)
                list.emplace_back (other->id, other->trackName.isEmpty() ? other->id.substring (0, 8) : other->trackName);
        return list;
    }

    // Parameters that differ from their defaults, for the report and the window.
    juce::StringArray changedSettings() const
    {
        juce::StringArray out;
        for (auto* p : getParameters())
            if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (p))
                if (std::abs (r->getValue() - r->getDefaultValue()) > 1.0e-4f)
                    out.add (r->getName (64) + " " + r->getCurrentValueAsText() + r->getLabel().trimStart().replace ("dB", " dB").replace ("Hz", " Hz").replace ("ms", " ms"));
        return out;
    }

    juce::AudioProcessorValueTreeState apvts { *this, nullptr, "QualiaParameters", params::layout() };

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

    std::atomic<bool> keyValid { false };
    std::atomic<float> compGr { 0 }, duckGr { 0 }, deEssGr { 0 }, bandGr[5] {};
    std::atomic<double> cpuAvg { 0 }, cpuMax { 0 };
    std::atomic<int> keySlot { -1 };
    std::atomic<bool> playing { false }, looping { false }, hasTime { false }, hasLoop { false };
    std::atomic<int64_t> position { 0 }, offlineBlocks { 0 }, realtimeBlocks { 0 }, cycleEdge { 0 }, cycleInside { 0 };
    std::atomic<double> bpm { 0 }, loopStart { 0 }, loopEnd { 0 }, rate { 0 };
    std::atomic<int> lastBlock { 0 }, maxBlock { 0 };
    std::atomic<int64_t> keyReady { 0 }, keyLate { 0 }, keyStale { 0 }, keyChecks { 0 }, keyMaxLate { 0 }, keyMaxLead { 0 };
    std::atomic<int> nameUpdates { 0 }, saves { 0 }, duplicateIds { 0 };
    juce::String hostName, userName, nameSource { "none" };   // guarded by session->lock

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
    }

    // The key track's levels for this block, if it has published a block that ends no more than
    // one long buffer before this one (tracks render in parallel, so a key can be a buffer late).
    KeyInput readKey (int64_t start, int n) const noexcept
    {
        KeyInput k;
        const int slot = keySlot.load (std::memory_order_relaxed);
        if (slot < 0 || slot >= Session::maxSlots || session->slots[slot].owner.load (std::memory_order_relaxed) == 0)
            return k;
        const auto& ks = session->slots[slot];
        const int64_t theirEnd = ks.publishedEnd.load (std::memory_order_acquire);
        const int64_t lateBy = (start + n) - theirEnd;
        if (theirEnd == std::numeric_limits<int64_t>::min() || lateBy > 4096 + n || lateBy < -(int64_t) (2 * getSampleRate()))
            return k;
        k.valid = true;
        k.broadDb = ks.broadDb.load (std::memory_order_relaxed);
        for (int b = 0; b < numKeyBands; ++b)
            k.bandDb[b] = ks.bandDb[b].load (std::memory_order_relaxed);
        return k;
    }

    void resolveKeySource()
    {
        int slot = -1;
        if (keySource.isNotEmpty())
        {
            const juce::ScopedLock sl (session->lock);
            for (auto* other : session->members)
                if (other != &member && other->id == keySource)
                    slot = other->slot;
        }
        keySlot.store (slot);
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
        resolveKeySource();   // the key track may have been added or reopened since
        {
            const juce::ScopedLock sl (session->lock);
            if (member.main) session->coachHost = this;
            else if (session->coachHost == this) session->coachHost = nullptr;
        }
        if (coach.passReady && ! coach.busy)
        {
            const auto what = coach.awaitPass;
            coach.passReady = false;
            coach.awaitPass = {};
            const auto& a = analyses.back();
            const auto range = juce::String ((double) a.firstSample / a.sampleRate, 1) + " to " + juce::String ((double) a.endSample / a.sampleRate, 1) + " s";
            coachNote ("New pass measured (" + range + "). The coach continues.",
                       "[Qualia note] The pass you waited for (" + what + ") is measured: Cycle area " + range + ". Continue the session.");
        }

        int start1, size1, start2, size2;
        const int ready = passFifo.getNumReady();
        const int before = (int) passes.size();
        passFifo.prepareToRead (ready, start1, size1, start2, size2);
        for (int i = 0; i < size1; ++i) passes.push_back (passRing[(size_t) (start1 + i)]);
        for (int i = 0; i < size2; ++i) passes.push_back (passRing[(size_t) (start2 + i)]);
        passFifo.finishedRead (size1 + size2);
        if (ready > 0)
        {
            lastPassArrivedMs = juce::Time::getMillisecondCounterHiRes();
            noteNewPasses (before);
        }
        while (passes.size() > 20)
            passes.erase (passes.begin());
        analyseLatestPass();
        writeReport();
    }

    // Main instance only: once a complete pass over the Cycle has finished and the analysis
    // thread has caught up, gather every track's frames for that pass and analyse them together.
    // Main instance only. Each new pass over the whole Cycle (or a long free pass) is analysed
    // once, across every track, on a background thread: the analysis thread needs a moment to
    // close the last frames, so it starts 600 ms after the pass ends.
    void analyseLatestPass()
    {
        collectAnalysisResult();
        if (! isMain())
            return;
        if (newPassForAnalysis && ! analysisRunning.load()
            && juce::Time::getMillisecondCounterHiRes() - lastPassArrivedMs >= 600.0)
        {
            newPassForAnalysis = false;
            startAnalysis (passForAnalysis);
        }
    }

    void noteNewPasses (int from)
    {
        for (size_t i = (size_t) from; i < passes.size(); ++i)
        {
            const auto& p = passes[i];
            if (p.complete || (p.kind == PassKind::free && p.m.samples > (int64_t) (getSampleRate() * 2)))
            {
                passForAnalysis = p;
                newPassForAnalysis = true;
            }
        }
    }

    void startAnalysis (const PassResult pass)
    {
        const int64_t fl = sink.frameLength();
        const int64_t first = pass.firstSample / fl, last = (pass.endSample - 1) / fl;
        struct Source { AnalysisSink* sink; std::string id, name; bool main; };
        auto sources = std::make_shared<std::vector<Source>>();
        {
            const juce::ScopedLock sl (session->lock);
            for (auto* other : session->sinks)
            {
                const auto& mb = other->member;
                const auto name = mb.trackName.isNotEmpty() ? mb.trackName : "Unnamed track " + mb.id.substring (0, 4);
                sources->push_back ({ other, mb.id.toStdString(), name.toStdString(), other == &sink });
            }
        }
        const double passRate = getSampleRate();
        analysisRunning = true;
        // Sinks stay valid while the job runs: an instance leaving takes the session lock, and
        // frames are read under each sink's own lock after checking it is still in the session.
        analysisPool.addJob ([this, sources, first, last, pass, passRate]
        {
            std::vector<analysis::TrackFrames> tracks;
            for (const auto& src : *sources)
            {
                std::vector<analysis::Frame> frames;
                {
                    const juce::ScopedLock sl (session->lock);
                    if (std::find (session->sinks.begin(), session->sinks.end(), src.sink) == session->sinks.end())
                        continue;
                    frames = src.sink->framesBetween (first, last);
                }
                if (std::none_of (frames.begin(), frames.end(), [] (const analysis::Frame& f) { return analysis::active (f); }))
                    continue;   // silent or idle in this pass
                analysis::TrackFrames t;
                t.id = src.id; t.name = src.name; t.main = src.main; t.frames = std::move (frames);
                tracks.push_back (std::move (t));
            }
            analysis::findBuses (tracks);
            {
                // Keep the frames of the last 8 analysed passes for re-analysis.
                auto folder = reportFolder().getChildFile ("sessions").getChildFile ("frames");
                folder.createDirectory();
                auto file = folder.getChildFile (juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S") + ".qframes");
                analysis::writeFrames (file.getFullPathName().toStdString(), pass.firstSample, pass.endSample, passRate, tracks);
                auto old = folder.findChildFiles (juce::File::findFiles, false, "*.qframes");
                std::sort (old.begin(), old.end(), [] (const juce::File& x, const juce::File& y) { return x.getFileName() < y.getFileName(); });
                for (int k = 0; k + 8 < old.size(); ++k) old.getReference (k).deleteFile();
            }
            const analysis::TrackFrames* mixFrames = nullptr;
            for (const auto& t : tracks) if (t.main) mixFrames = &t;

            PassAnalysis a;
            a.firstSample = pass.firstSample; a.endSample = pass.endSample;
            a.sampleRate = passRate; a.offline = pass.offline;
            a.analysedAt = juce::Time::getCurrentTime().toISO8601 (true);
            for (const auto& t : tracks)
            {
                a.tracks.push_back (analysis::summarize (t.id, t.name, t.main, t.frames));
                a.tracks.back().bus = t.bus;
                for (const auto& h : t.holds) a.tracks.back().holds.push_back (h);
            }
            a.conflicts = analysis::findConflicts (tracks, 20);
            if (mixFrames != nullptr)
                a.contributions = analysis::estimateContributions (tracks, *mixFrames, &a.contributionFitError);
            {
                const juce::ScopedLock rl (resultLock);
                pendingResult = std::make_unique<PassAnalysis> (std::move (a));
            }
            analysisRunning = false;
        });
    }

    // Message thread: takes a finished analysis, compares it with the previous pass over the
    // same area, keeps it, saves it with the project and writes the session file.
    void collectAnalysisResult()
    {
        std::unique_ptr<PassAnalysis> result;
        {
            const juce::ScopedLock rl (resultLock);
            result = std::move (pendingResult);
        }
        if (result == nullptr)
            return;
        auto& a = *result;
        for (auto it = analyses.rbegin(); it != analyses.rend(); ++it)
            if (it->firstSample == a.firstSample && it->endSample == a.endSample)
            {
                a.changes = analysis::comparePasses (it->tracks, a.tracks, it->contributions, a.contributions, 1.0);
                a.comparedWithPass = 1;
                break;
            }
        analyses.push_back (std::move (a));
        while (analyses.size() > 8)
            analyses.erase (analyses.begin());
        analysisRestored = false;
        latestAnalysisJson = juce::JSON::toString (json::toVar (analyses.back()), true);
        auto file = reportFolder().getChildFile ("sessions").getChildFile (member.id + ".json");
        file.getParentDirectory().createDirectory();
        file.replaceWithText (latestAnalysisJson);
        juce::Array<juce::var> history;   // every analysis kept, oldest first
        for (const auto& kept : analyses) history.add (json::toVar (kept));
        file.getSiblingFile (member.id + "-history.json").replaceWithText (juce::JSON::toString (juce::var (history)));
        coachVerifyIfDue();   // after the history is on disk: the coach service reads it
        qualiaCheck();
        if (coach.awaitPass.isNotEmpty()) coach.passReady = true;   // sent from the timer once the coach is free
    }

public:
    //==========================================================================
    // Coach (Phase 5). Main instance only; everything here runs on the message thread.
    CoachState coach;
    double appliedAtMs = 0, appliedPassSeconds = 0;

    int lastTab = 0;   // the editor's open tab, kept with the project
    const PassAnalysis* lastAnalysis() const { return analyses.empty() ? nullptr : &analyses.back(); }
    Session& sessionRef() { return *session; }
    std::atomic<int> identifyLeft { 0 };   // samples left of a "find this track" signal

    // The instance that holds the project's coach conversation (the Qualia on Stereo Out), if any.
    Processor* coachMain() const
    {
        const juce::ScopedLock sl (session->lock);
        return static_cast<Processor*> (session->coachHost);
    }

    juce::String displayName() const
    {
        const juce::ScopedLock sl (session->lock);
        return member.trackName.isNotEmpty() ? member.trackName : "Unnamed track " + member.id.substring (0, 4);
    }

    // A copy of the conversation next to the session files, so it survives quitting without saving
    // and is restored when the project's saved state has none.
    juce::File coachBackup() const { return reportFolder().getChildFile ("sessions").getChildFile (member.id + "-coach.json"); }
    void saveCoach()
    {
        coachBackup().getParentDirectory().createDirectory();
        coachBackup().replaceWithText (juce::JSON::toString (coach.toVar(), true));
    }

    // from: the track whose Qualia the message was typed in (empty on Stereo Out).
    // A message from Qualia itself (not typed): shown as a dim note, sent to the coach as such.
    void coachNote (const juce::String& shown, const juce::String& toCoach) { coachSend (toCoach, {}, shown); }

    void coachStart()
    {
        if (coach.lines.empty())
            coachNote ("Starting a mix session with the coach.",
                       "[Qualia note] The musician opened the coach for this project. Start the mix session.");
    }

    void coachSend (const juce::String& text, const juce::String& from = {}, const juce::String& noteShown = {})
    {
        juce::Array<juce::var> files;
        juce::StringArray names;
        for (const auto& a : coach.pending)
        {
            auto* f = new juce::DynamicObject();
            f->setProperty ("name", a.name); f->setProperty ("kind", a.kind);
            f->setProperty ("mediaType", a.mediaType); f->setProperty ("data", a.data);
            files.add (juce::var (f));
            names.add (a.name);
        }
        coach.pending.clear();
        auto shown = text;
        if (! names.isEmpty()) shown << (text.isEmpty() ? "" : "\n") << "[attached: " << names.joinIntoString (", ") << "]";
        if (noteShown.isNotEmpty()) coach.lines.push_back ({ "Qualia", noteShown });
        else coach.lines.push_back ({ "You", shown, from });
        saveCoach();
        auto* body = new juce::DynamicObject();
        body->setProperty ("message", text);
        body->setProperty ("fromTrack", from);
        body->setProperty ("attachments", files);
        body->setProperty ("mainId", member.id);
        body->setProperty ("brief", coach.brief);
        body->setProperty ("plan", coach.plan);
        juce::Array<juce::var> history;
        for (size_t i = coach.lines.size() > 13 ? coach.lines.size() - 13 : 0; i + 1 < coach.lines.size(); ++i)
        {
            auto* h = new juce::DynamicObject();
            h->setProperty ("who", coach.lines[i].who);
            h->setProperty ("text", coach.lines[i].text);
            history.add (juce::var (h));
        }
        body->setProperty ("history", history);
        coach.post ("/api/qualia/chat", juce::var (body), [this] (const juce::var& reply, const juce::String& error)
        {
            if (error.isNotEmpty()) { coach.lines.push_back ({ "Qualia", error }); saveCoach(); return; }
            coach.lines.push_back ({ "Coach", reply.getProperty ("reply", {}).toString() });
            if (reply.getProperty ("brief", {}).isObject()) coach.brief = reply.getProperty ("brief", {});
            if (auto* steps = reply.getProperty ("plan", {}).getArray())
            {
                coach.plan = reply.getProperty ("plan", {});
                juce::String t;
                for (const auto& st : *steps)
                {
                    const auto status = st.getProperty ("status", "todo").toString();
                    t << (status == "done" ? juce::String (juce::CharPointer_UTF8 ("\xe2\x9c\x93 ")) : status == "doing" ? juce::String (juce::CharPointer_UTF8 ("\xe2\x96\xb6 ")) : juce::String (juce::CharPointer_UTF8 ("\xe2\x97\x8b ")))
                      << st.getProperty ("title", {}).toString() << "\n";
                }
                coach.lines.push_back ({ "Plan", t.trimEnd() });
            }
            const auto wait = reply.getProperty ("awaitPass", {});
            coach.awaitPass = wait.isString() ? wait.toString() : juce::String();
            coach.passReady = false;
            saveCoach();
            const auto proposal = reply.getProperty ("proposal", {});
            if (proposal.isObject())
            {
                for (auto& old : coach.sets)
                    if (old.state == ChangeSet::State::proposed) old.state = ChangeSet::State::rejected;
                auto set = CoachState::parseProposal (proposal);
                juce::String t = "Proposed change set: " + set.summary;
                for (const auto& c : set.changes)
                    t << "\n  - " << c.track << ", " << c.name << ": " << juce::String (c.from, 2) << " -> "
                      << juce::String (c.to, 2) << " " << c.unit << "  (" << c.reason << ")";
                if (set.expected.isNotEmpty()) t << "\n  Expected: " << set.expected;
                t << "\n  Press Apply changes to hear it, then Undo last set if you don't like it.";
                coach.lines.push_back ({ "Coach", t });
                saveCoach();
                coach.sets.push_back (std::move (set));
            }
        });
    }

    std::function<bool (const juce::String&, float, float&)> setterFor (const juce::String& trackId)
    {
        const juce::ScopedLock sl (session->lock);
        for (auto* m : session->members)
            if (m->id == trackId) return m->setParameter;
        return {};
    }

    void coachApply()
    {
        for (auto& set : coach.sets)
            if (set.state == ChangeSet::State::proposed)
            {
                int done = 0, missing = 0;
                for (auto& c : set.changes)
                {
                    auto setter = setterFor (c.trackId);
                    if (setter && setter (c.param, c.to, c.previous)) { c.applied = true; ++done; }
                    else ++missing;
                }
                set.state = ChangeSet::State::applied;
                set.appliedAt = juce::Time::getCurrentTime().toISO8601 (true);
                appliedAtMs = juce::Time::getMillisecondCounterHiRes();
                appliedPassSeconds = analyses.empty() || analyses.back().sampleRate <= 0 ? 0
                    : (double) (analyses.back().endSample - analyses.back().firstSample) / analyses.back().sampleRate;
                juce::String t = "Applied " + juce::String (done) + " change" + (done == 1 ? "" : "s") + ".";
                if (missing > 0) t << " " << missing << " could not be applied (that track's Qualia is gone).";
                t << " Play the loop once more and I'll check whether it did what I expected.";
                coach.lines.push_back ({ "Qualia", t });
                saveCoach();
                return;
            }
    }

    void coachReject()
    {
        for (auto& set : coach.sets)
            if (set.state == ChangeSet::State::proposed)
            {
                set.state = ChangeSet::State::rejected;
                coach.lines.push_back ({ "Qualia", "Change set rejected. Nothing was changed." });
                saveCoach();
            }
    }

    void coachUndo()
    {
        for (auto it = coach.sets.rbegin(); it != coach.sets.rend(); ++it)
            if (it->state == ChangeSet::State::applied)
            {
                int restored = 0;
                for (auto c = it->changes.rbegin(); c != it->changes.rend(); ++c)
                    if (c->applied)
                        if (auto setter = setterFor (c->trackId))
                        {
                            float ignored = 0;
                            if (setter (c->param, c->previous, ignored)) ++restored;
                        }
                it->state = ChangeSet::State::undone;
                coach.lines.push_back ({ "Qualia", "Undone: " + it->summary + " (" + juce::String (restored) + " settings put back)." });
                saveCoach();
                return;
            }
    }

    // After every pass: Qualia's own checks (no Claude call). New findings appear in the chat as
    // "Qualia check" lines; everything found is logged for review.
    void qualiaCheck()
    {
        auto* body = new juce::DynamicObject();
        body->setProperty ("mainId", member.id);
        juce::Array<juce::var> applied;
        for (const auto& set : coach.sets)
            if (set.state == ChangeSet::State::applied)
                for (const auto& c : set.changes)
                    if (c.applied)
                    {
                        auto* x = new juce::DynamicObject();
                        x->setProperty ("trackId", c.trackId); x->setProperty ("track", c.track);
                        x->setProperty ("param", c.param); x->setProperty ("to", c.to);
                        applied.add (juce::var (x));
                    }
        body->setProperty ("applied", applied);
        coach.post ("/api/qualia/check", juce::var (body), [this] (const juce::var& reply, const juce::String& error)
        {
            if (error.isNotEmpty()) return;   // the coach's own errors show when you talk to it
            if (auto* list = reply.getProperty ("issues", {}).getArray())
            {
                for (const auto& i : *list)
                    coach.lines.push_back ({ "Check", i.getProperty ("text", {}).toString() });
                if (! list->isEmpty()) saveCoach();
            }
        }, true);
    }

    // After a new analysis: if a change set was applied and a whole loop has played since, ask
    // the coach to check the result against what it expected.
    void coachVerifyIfDue()
    {
        for (auto& set : coach.sets)
            if (set.state == ChangeSet::State::applied && ! set.verified
                && juce::Time::getMillisecondCounterHiRes() - appliedAtMs > (appliedPassSeconds + 1.0) * 1000.0)
            {
                set.verified = true;
                auto* body = new juce::DynamicObject();
                body->setProperty ("changeSetId", set.id);
                body->setProperty ("appliedAt", set.appliedAt);
                body->setProperty ("mainId", member.id);
                const auto id = set.id;
                coach.post ("/api/qualia/verify", juce::var (body), [this, id] (const juce::var& reply, const juce::String& error)
                {
                    // "retry": no fair comparison yet (e.g. the Cycle area changed); try after the next pass,
                    // and say why only once.
                    const bool retry = error.isEmpty() && (bool) reply.getProperty ("retry", false);
                    for (auto& s : coach.sets)
                        if (s.id == id && retry) { s.verified = false; if (s.retryNoted) return; s.retryNoted = true; }
                    coach.lines.push_back ({ retry ? "Qualia" : "Coach", error.isNotEmpty() ? error : reply.getProperty ("reply", {}).toString() });
                    saveCoach();
                });
                return;
            }
    }

    // Plain-language lines about the latest analysis, for the window.
    juce::StringArray analysisLines() const
    {
        juce::StringArray out;
        if (analyses.empty())
        {
            out.add (isMain() ? "Mix analysis: play the Cycle area once to measure every track."
                              : "Mix analysis: done by the Qualia on Stereo Out.");
            return out;
        }
        const auto& a = analyses.back();
        const double sr = a.sampleRate > 0 ? a.sampleRate : 48000.0;
        juce::String head = analysisRestored ? "Last analysis (saved with the project): " : "Last analysis: ";
        head << juce::String ((double) a.firstSample / sr, 1) << " to " << juce::String ((double) a.endSample / sr, 1) << " s, "
             << (int) a.tracks.size() - (a.mix() ? 1 : 0) << " tracks playing ("
             << (int) std::count_if (a.tracks.begin(), a.tracks.end(), [] (const analysis::TrackSummary& t) { return t.bus; })
             << " of them stacks or buses)";
        out.add (head);
        if (const auto* m = a.mix())
            out.add ("  Mix: " + juce::String (m->loud.integrated, 1) + " LUFS, range " + juce::String (m->loud.range, 1)
                     + " LU, true peak " + juce::String (m->truePeakDb, 1) + " dB");
        for (size_t i = 0; i < a.conflicts.size() && i < 3; ++i)
        {
            const auto& c = a.conflicts[i];
            out.add ("  " + juce::String (c.masker) + " covers " + juce::String (c.target) + " at "
                     + juce::String (juce::roundToInt (c.lowHz)) + " to " + juce::String (juce::roundToInt (c.highHz)) + " Hz, "
                     + juce::String (juce::roundToInt (c.share * 100)) + "% of the time");
        }
        if (a.comparedWithPass)
        {
            if (a.changes.empty()) out.add ("  Since the last pass: no level changes of 1 dB or more");
            for (size_t i = 0; i < a.changes.size() && i < 3; ++i)
                out.add ("  Since the last pass: " + juce::String (a.changes[i].name) + " "
                         + juce::String (a.changes[i].deltaDb, 1) + " dB (" + juce::String (a.changes[i].what) + ")");
        }
        return out;
    }

    bool isMain() const { const juce::ScopedLock sl (session->lock); return member.main; }

private:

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
        o->setProperty ("nameSource", getNameSource());
        o->setProperty ("saves", saves.load());
        o->setProperty ("copiedFromAnotherInstance", duplicateIds.load() > 0);
        o->setProperty ("channels", getTotalNumInputChannels());
        o->setProperty ("monoOnStereoOut", v.main && getTotalNumInputChannels() == 1);
        o->setProperty ("settingsChanged", changedSettings());
        o->setProperty ("keySource", keySource);
        {
            // Current settings with their ranges, for the agent.
            juce::Array<juce::var> settings;
            for (auto* p : getParameters())
                if (auto* rp = dynamic_cast<juce::RangedAudioParameter*> (p))
                {
                    const auto& r = rp->getNormalisableRange();
                    auto* x = new juce::DynamicObject();
                    x->setProperty ("id", rp->getParameterID());
                    x->setProperty ("name", rp->getName (64));
                    x->setProperty ("value", r.convertFrom0to1 (rp->getValue()));
                    x->setProperty ("min", r.start);
                    x->setProperty ("max", r.end);
                    x->setProperty ("unit", rp->getLabel());
                    settings.add (juce::var (x));
                }
            o->setProperty ("settings", settings);
        }
        o->setProperty ("keyConnected", keySlot.load() >= 0);
        o->setProperty ("keyValid", keyValid.load());
        auto* gr = new juce::DynamicObject();
        gr->setProperty ("compressor", compGr.load());
        gr->setProperty ("ducker", duckGr.load());
        gr->setProperty ("deEsser", deEssGr.load());
        juce::Array<juce::var> bands;
        for (auto& b : bandGr) bands.add (b.load());
        gr->setProperty ("bands", bands);
        o->setProperty ("reductionDb", juce::var (gr));
        o->setProperty ("analysisDroppedSamples", (juce::int64) sink.dropped.load());
        o->setProperty ("analysesKept", (int) analyses.size());
        o->setProperty ("lastAnalysisRestoredFromSave", analysisRestored);
        o->setProperty ("lastAnalysisAt", analyses.empty() ? juce::var() : juce::var (analyses.back().analysedAt));
        o->setProperty ("cpuAveragePercent", std::round (cpuAvg.load() * 1000.0) / 1000.0);
        o->setProperty ("cpuMaxPercent", std::round (cpuMax.load() * 1000.0) / 1000.0);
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
    AnalysisSink sink { member };
    std::vector<PassAnalysis> analyses;   // message thread
    juce::String latestAnalysisJson;
    bool analysisRestored = false;
    double lastPassArrivedMs = 0;
    PassResult passForAnalysis;
    bool newPassForAnalysis = false;
    std::atomic<bool> analysisRunning { false };
    juce::CriticalSection resultLock;
    std::unique_ptr<PassAnalysis> pendingResult;   // guarded by resultLock
    juce::ThreadPool analysisPool { juce::ThreadPoolOptions{}.withNumberOfThreads (1).withThreadName ("Qualia mix analysis") };
    Capture capture;
    params::Bindings bindings { apvts };
    TrackProcessor dsp;
    juce::String keySource;
    juce::AbstractFifo passFifo { 32 };
    std::array<PassResult, 32> passRing;
    std::vector<PassResult> passes;   // message thread
    juce::String restoredFrom, restoredTrackName, reportPath, lastJson;
};

//==============================================================================
// The Processor tab: every parameter, grouped by stage. Sliders have − and + buttons that
// move the value by one musical step (0.5 dB, a semitone, 10 % of a time).
class ParamRow final : public juce::Component
{
public:
    ParamRow (juce::AudioProcessorValueTreeState& state, const juce::String& id, const juce::String& label)
        : param (*state.getParameter (id))
    {
        name.setText (label, juce::dontSendNotification);
        name.setColour (juce::Label::textColourId, juce::Colours::white.withAlpha (0.85f));
        addAndMakeVisible (name);
        if (dynamic_cast<juce::AudioParameterBool*> (&param) != nullptr)
        {
            toggleAttach = std::make_unique<juce::ButtonParameterAttachment> (param, toggle);
            addAndMakeVisible (toggle);
            return;
        }
        slider.setSliderStyle (juce::Slider::LinearHorizontal);
        slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 90, 20);
        sliderAttach = std::make_unique<juce::SliderParameterAttachment> (param, slider);
        addAndMakeVisible (slider);
        for (auto* b : { &minus, &plus })
            addAndMakeVisible (*b);
        minus.onClick = [this] { nudge (-1); };
        plus.onClick = [this] { nudge (1); };
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (0, 2);
        name.setBounds (r.removeFromLeft (170));
        if (toggleAttach != nullptr) { toggle.setBounds (r.removeFromLeft (40)); return; }
        minus.setBounds (r.removeFromLeft (26));
        plus.setBounds (r.removeFromRight (26));
        slider.setBounds (r.reduced (4, 0));
    }

private:
    void nudge (int step)
    {
        const float direction = (float) step;
        auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (&param);
        if (ranged == nullptr) return;
        const auto range = ranged->getNormalisableRange();
        const float now = range.convertFrom0to1 (ranged->getValue());
        const auto label = ranged->getLabel();
        float next;
        if (label == "Hz")       next = now * std::pow (2.0f, direction / 12.0f);
        else if (label == "ms")  next = now * (direction > 0 ? 1.1f : 1.0f / 1.1f);
        else if (label == "dB")  next = std::round ((now + 0.5f * direction) * 2.0f) / 2.0f;
        else                     next = now + direction * juce::jmax (range.interval, (range.end - range.start) / 40.0f);
        next = juce::jlimit (range.start, range.end, next);
        ranged->beginChangeGesture();
        ranged->setValueNotifyingHost (range.convertTo0to1 (next));
        ranged->endChangeGesture();
    }

    juce::RangedAudioParameter& param;
    juce::Label name;
    juce::Slider slider;
    juce::ToggleButton toggle;
    juce::TextButton minus { "-" }, plus { "+" };
    std::unique_ptr<juce::SliderParameterAttachment> sliderAttach;
    std::unique_ptr<juce::ButtonParameterAttachment> toggleAttach;
};

class ControlsView final : public juce::Component
{
public:
    explicit ControlsView (juce::AudioProcessorValueTreeState& state)
    {
        auto section = [this] (const juce::String& title) { items.push_back ({ title, nullptr }); };
        auto row = [&] (const juce::String& id, const juce::String& label)
        {
            auto r = std::make_unique<ParamRow> (state, id, label);
            content.addAndMakeVisible (*r);
            items.push_back ({ {}, r.get() });
            rows.push_back (std::move (r));
        };
        section ("Input");
        row ("inGain", "Gain"); row ("pan", "Pan"); row ("width", "Width");
        section ("High-pass");
        row ("hpOn", "On"); row ("hpFreq", "Frequency");
        for (int b = 0; b < 5; ++b)
        {
            section (params::bandName (b));
            row (params::bandId (b, "Gain"), "Gain");
            row (params::bandId (b, "Freq"), "Frequency");
            row (params::bandId (b, "Q"), b == 0 || b == 4 ? "Slope (Q)" : "Width (Q)");
            row (params::bandId (b, "Dyn"), "Dynamic");
            row (params::bandId (b, "DynThr"), "Dynamic threshold");
            row (params::bandId (b, "DynRange"), "Dynamic range");
            row (params::bandId (b, "Keyed"), "Keyed from other track");
        }
        section ("De-esser");
        row ("deessOn", "On"); row ("deessFreq", "Frequency"); row ("deessThr", "Threshold"); row ("deessRange", "Range");
        section ("Compressor");
        row ("compOn", "On"); row ("compThr", "Threshold"); row ("compRatio", "Ratio"); row ("compAttack", "Attack");
        row ("compRelease", "Release"); row ("compKnee", "Knee"); row ("compMakeup", "Makeup");
        section ("Ducker (keyed from the Session tab's key track)");
        row ("duckOn", "On"); row ("duckThr", "Key threshold"); row ("duckDepth", "Depth");
        row ("duckAttack", "Attack"); row ("duckRelease", "Release");

        viewport.setViewedComponent (&content, false);
        viewport.setScrollBarsShown (true, false);
        addAndMakeVisible (viewport);
    }

    void resized() override
    {
        viewport.setBounds (getLocalBounds());
        const int w = getWidth() - viewport.getScrollBarThickness() - 24;
        int y = 6;
        for (auto& item : items)
        {
            if (item.row == nullptr) { y += 10; item.titleY = y; y += 24; continue; }
            item.row->setBounds (12, y, w, 28);
            y += 28;
        }
        content.setSize (getWidth() - viewport.getScrollBarThickness(), y + 12);
        content.titles.clear();
        for (const auto& item : items)
            if (item.row == nullptr) content.titles.push_back ({ item.title, item.titleY });
        content.repaint();
    }

private:
    struct Content final : public juce::Component
    {
        std::vector<std::pair<juce::String, int>> titles;
        void paint (juce::Graphics& g) override
        {
            g.fillAll (juce::Colour (0xff17131f));
            g.setColour (juce::Colour (0xffb58cff));
            g.setFont (juce::FontOptions (15.0f, juce::Font::bold));
            for (const auto& [t, y] : titles)
                g.drawText (t, 12, y, getWidth() - 24, 22, juce::Justification::left);
        }
    };

    struct Item { juce::String title; ParamRow* row; int titleY = 0; };
    std::vector<Item> items;
    std::vector<std::unique_ptr<ParamRow>> rows;
    Content content;
    juce::Viewport viewport;
};

// The Session tab: what this instance knows about Logic, the session, its key and its last pass.
class SessionView final : public juce::Component, private juce::Timer
{
public:
    explicit SessionView (Processor& p) : proc (p)
    {
        for (auto* b : { &resetTiming, &openFolder })
            addAndMakeVisible (*b);
        addAndMakeVisible (keyLabel);
        addAndMakeVisible (keyChoice);
        addAndMakeVisible (nameLabel);
        addAndMakeVisible (nameField);
        nameLabel.setText ("Name", juce::dontSendNotification);
        nameField.setTextToShowWhenEmpty ("only if Logic sends none", juce::Colours::grey);
        nameField.setText (proc.getUserName(), false);
        nameField.onReturnKey = nameField.onFocusLost = [this] { proc.setUserName (nameField.getText()); refreshKeyChoice(); };
        keyLabel.setText ("Key from", juce::dontSendNotification);
        keyChoice.onChange = [this]
        {
            const int i = keyChoice.getSelectedId() - 2;
            proc.setKeySource (i >= 0 && i < (int) keyIds.size() ? keyIds[(size_t) i] : juce::String());
        };
        resetTiming.onClick = [this] { proc.resetTiming(); };
        openFolder.onClick = [] { auto f = reportFolder(); f.createDirectory(); f.revealToUser(); };
        refreshKeyChoice();
        startTimerHz (8);
    }

    void resized() override
    {
        auto top = getLocalBounds().reduced (16, 0).removeFromTop (34).withTrimmedTop (6);
        keyLabel.setBounds (top.removeFromLeft (70));
        keyChoice.setBounds (top.removeFromLeft (200));
        top.removeFromLeft (12);
        nameLabel.setBounds (top.removeFromLeft (48));
        nameField.setBounds (top.removeFromLeft (180));
        auto row = getLocalBounds().removeFromBottom (44).reduced (10, 8);
        const int w = row.getWidth() / 2;
        resetTiming.setBounds (row.removeFromLeft (w).reduced (3, 0));
        openFolder.setBounds (row.reduced (3, 0));
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff17131f));
        auto area = getLocalBounds().reduced (16, 12).withTrimmedBottom (40).withTrimmedTop (30);

        const auto v = proc.view();
        g.setColour (juce::Colour (0xffb58cff));
        g.setFont (juce::FontOptions (22.0f, juce::Font::bold));
        g.drawText ("Qualia  " + juce::String (v.main ? "main (Stereo Out)" : "track"), area.removeFromTop (30),
                    juce::Justification::left);

        juce::StringArray lines;
        lines.add ("Track: " + (v.trackName.isEmpty() ? juce::String ("(Logic has not sent a name)") : v.trackName)
                   + "   (name from " + proc.getNameSource() + ", updates: " + juce::String (proc.nameUpdates.load()) + ")");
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
        lines.add ("Key: " + juce::String (proc.getKeySource().isEmpty() ? "none chosen"
                                                                         : (proc.keyValid.load() ? "arriving" : "chosen, not arriving (track idle or stopped)"))
                   + ".  Reduction: comp " + juce::String (proc.compGr.load(), 1) + " dB, duck "
                   + juce::String (proc.duckGr.load(), 1) + " dB, de-ess " + juce::String (proc.deEssGr.load(), 1) + " dB");
        lines.add ("CPU: " + juce::String (proc.cpuAvg.load(), 2) + "% of the block time on average, peak "
                   + juce::String (proc.cpuMax.load(), 1) + "%");
        if (v.main && proc.getTotalNumInputChannels() == 1)
            lines.add ("Warning: Qualia runs in mono on this stereo output. Remove it and insert it again.");
        const auto changed = proc.changedSettings();
        lines.add ("Settings: " + (changed.isEmpty() ? juce::String ("all at default (pass-through)") : changed.joinIntoString (", ")));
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
        lines.addArray (proc.analysisLines());
        lines.add ("Report: " + (v.reportPath.isEmpty() ? juce::String ("not written yet") : v.reportPath));

        g.setColour (juce::Colours::white);
        g.setFont (juce::FontOptions (13.5f));
        for (const auto& line : lines)
            g.drawFittedText (line, area.removeFromTop (lines.size() > 20 ? 18 : 20), juce::Justification::left, 1);
    }

private:
    void timerCallback() override
    {
        if (++ticks % 8 == 0)
            refreshKeyChoice();
        repaint();
    }

    void refreshKeyChoice()
    {
        const auto members = proc.otherMembers();
        std::vector<juce::String> ids, names;
        for (const auto& [id, name] : members) { ids.push_back (id); names.push_back (name); }
        if (ids == keyIds && names == keyNames)
            return;
        keyIds = ids; keyNames = names;
        keyChoice.clear (juce::dontSendNotification);
        keyChoice.addItem ("None", 1);
        int selected = 1;
        for (size_t i = 0; i < ids.size(); ++i)
        {
            keyChoice.addItem (names[i], (int) i + 2);
            if (ids[i] == proc.getKeySource()) selected = (int) i + 2;
        }
        keyChoice.setSelectedId (selected, juce::dontSendNotification);
    }

    Processor& proc;
    juce::Label keyLabel;
    juce::ComboBox keyChoice;
    juce::Label nameLabel;
    juce::TextEditor nameField;
    std::vector<juce::String> keyIds, keyNames;
    int ticks = 0;
    juce::TextButton resetTiming { "Reset timing" }, openFolder { "Show reports" };
};

// Every Qualia in the project, so tracks Logic gave no name can be found and named: Find mutes that
// track for 3 s with three soft beeps (watch Logic's meters, or listen), then type its name here.
class TracksView final : public juce::Component, private juce::Timer
{
public:
    explicit TracksView (Processor& p) : proc (p)
    {
        heading.setText ("Tracks with Qualia. Press Find, watch Logic's mixer meters (the track goes quiet and beeps three times), "
                         "then type its name.", juce::dontSendNotification);
        heading.setColour (juce::Label::textColourId, juce::Colour (0xffd9c6ff));
        heading.setFont (juce::FontOptions (13.5f));
        heading.setMinimumHorizontalScale (1.0f);
        addAndMakeVisible (heading);
        unnamedOnly.setButtonText ("Only tracks without a name");
        unnamedOnly.setToggleState (true, juce::dontSendNotification);
        unnamedOnly.onClick = [this] { rebuild (true); };
        addAndMakeVisible (unnamedOnly);
        viewport.setViewedComponent (&list, false);
        viewport.setScrollBarsShown (true, false);
        addAndMakeVisible (viewport);
        rebuild (true);
        startTimerHz (1);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (12);
        heading.setBounds (r.removeFromTop (40));
        unnamedOnly.setBounds (r.removeFromTop (26));
        r.removeFromTop (6);
        viewport.setBounds (r);
        layoutRows();
    }

    void paint (juce::Graphics& g) override { g.fillAll (juce::Colour (0xff17131f)); }

private:
    struct Row
    {
        juce::String id;
        juce::Label code, info;
        juce::TextEditor name;
        juce::TextButton find { "Find" };
    };

    void timerCallback() override { rebuild (false); }

    // Rows follow the session's members; existing rows keep their text while you type.
    void rebuild (bool force)
    {
        struct Item { juce::String id, name; std::function<void (const juce::String&)> rename; std::function<void()> identify; bool main; };
        std::vector<Item> items;
        {
            const juce::ScopedLock sl (proc.sessionRef().lock);
            for (auto* m : proc.sessionRef().members)
                if (! m->main && m->rename && (! unnamedOnly.getToggleState() || m->trackName.isEmpty()))
                    items.push_back ({ m->id, m->trackName, m->rename, m->identify, m->main });
        }
        // What the last pass says about each track: how loud, a stack, or silent.
        std::map<std::string, juce::String> about;
        if (auto* mainProc = proc.coachMain())
            if (auto* a = mainProc->lastAnalysis())
                for (const auto& t : a->tracks)
                    about[t.id] = t.activeFrames == 0 ? juce::String ("silent in the last pass")
                                : juce::String (t.loud.integrated, 1) + " LUFS" + (t.bus ? ", a stack or bus (" + juce::String ((int) t.holds.size()) + " tracks)" : juce::String());
        std::sort (items.begin(), items.end(), [&] (const Item& x, const Item& y)
        {
            const bool xs = about.count (x.id.toStdString()) == 0, ys = about.count (y.id.toStdString()) == 0;
            if (xs != ys) return ys;                                  // tracks heard in the last pass first
            return x.name != y.name ? x.name < y.name : x.id < y.id;
        });
        juce::StringArray ids;
        for (const auto& it : items) ids.add (it.id);
        if (! force && ids == shownIds)
        {
            for (auto& row : rows)
            {
                const auto a = about.find (row->id.toStdString());
                row->info.setText (a != about.end() ? a->second : juce::String ("not in the last pass"), juce::dontSendNotification);
            }
            return;
        }
        shownIds = ids;
        rows.clear();
        for (const auto& it : items)
        {
            auto row = std::make_unique<Row>();
            row->id = it.id;
            row->code.setText (it.id.substring (0, 4), juce::dontSendNotification);
            row->code.setColour (juce::Label::textColourId, juce::Colours::grey);
            row->name.setText (it.name, false);
            row->name.setTextToShowWhenEmpty ("type the track's name", juce::Colours::grey);
            auto rename = it.rename;
            auto* ed = &row->name;
            row->name.onReturnKey = row->name.onFocusLost = [rename, ed] { if (rename) rename (ed->getText().trim()); };
            auto identify = it.identify;
            row->find.onClick = [identify] { if (identify) identify(); };
            const auto a = about.find (it.id.toStdString());
            row->info.setText (a != about.end() ? a->second : juce::String ("not in the last pass"), juce::dontSendNotification);
            row->info.setColour (juce::Label::textColourId, juce::Colour (0xffb9b2c6));
            for (auto* c : std::initializer_list<juce::Component*> { &row->code, &row->name, &row->find, &row->info })
                list.addAndMakeVisible (c);
            rows.push_back (std::move (row));
        }
        layoutRows();
    }

    void layoutRows()
    {
        const int w = juce::jmax (300, viewport.getWidth() - viewport.getScrollBarThickness() - 2);
        list.setSize (w, juce::jmax (1, (int) rows.size() * 32));
        int y = 0;
        for (auto& row : rows)
        {
            auto r = juce::Rectangle<int> (0, y, w, 30).reduced (0, 2);
            row->code.setBounds (r.removeFromLeft (46));
            row->find.setBounds (r.removeFromLeft (54));
            r.removeFromLeft (8);
            row->name.setBounds (r.removeFromLeft (juce::jmax (140, w / 3)));
            r.removeFromLeft (8);
            row->info.setBounds (r);
            y += 32;
        }
    }

    Processor& proc;
    juce::Label heading;
    juce::ToggleButton unnamedOnly;
    juce::Viewport viewport;
    juce::Component list;
    std::vector<std::unique_ptr<Row>> rows;
    juce::StringArray shownIds;
};

class Editor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit Editor (Processor& p)
        : AudioProcessorEditor (p), owner (p), controls (p.apvts), session (p), tracks (p),
          // Every track's Coach tab shows the one conversation held by the Qualia on Stereo Out.
          coachView ({ [&p] { auto* m = p.coachMain(); return m != nullptr ? &m->coach : nullptr; },
                       [&p] (const juce::String& t) { if (auto* m = p.coachMain()) m->coachSend (t, p.isMain() ? juce::String() : p.displayName()); },
                       [&p] { if (auto* m = p.coachMain()) m->coachApply(); },
                       [&p] { if (auto* m = p.coachMain()) m->coachReject(); },
                       [&p] { if (auto* m = p.coachMain()) m->coachUndo(); },
                       [&p] { return p.isMain(); },
                       [&p] { if (auto* m = p.coachMain()) m->coachStart(); },
                       [&p] { if (auto* m = p.coachMain()) m->saveCoach(); } })
    {
        tabs.addTab ("Processor", juce::Colour (0xff17131f), &controls, false);
        tabs.addTab ("Session", juce::Colour (0xff17131f), &session, false);
        tabs.addTab ("Coach", juce::Colour (0xff17131f), &coachView, false);
        tabs.addTab ("Tracks", juce::Colour (0xff17131f), &tracks, false);
        tabs.setCurrentTabIndex (juce::jlimit (0, 3, p.lastTab));   // the tab open last time
        addAndMakeVisible (tabs);
        wordmark = juce::ImageCache::getFromMemory (BinaryData::wordmark_png, BinaryData::wordmark_pngSize);
        timerCallback();
        startTimerHz (1);
        setResizable (true, true);
        setResizeLimits (480, 420, 1200, 1400);
        setSize (600, 704);
        // For checking the look without a DAW: QUALIA_SNAPSHOT=/path/prefix saves each tab as a PNG.
        if (auto* path = std::getenv ("QUALIA_SNAPSHOT"))
        {
            const juce::String prefix (path);
            if (auto* draft = std::getenv ("QUALIA_SNAPSHOT_TEXT")) coachView.setDraft (juce::String::fromUTF8 (draft));
            juce::Component::SafePointer<Editor> self (this);
            juce::Timer::callAfterDelay (400, [self, prefix]
            {
                if (self == nullptr) return;
                for (int t = 0; t < self->tabs.getNumTabs(); ++t)
                {
                    self->tabs.setCurrentTabIndex (t);
                    juce::PNGImageFormat png;
                    juce::FileOutputStream out (juce::File (prefix + "-" + juce::String (t) + ".png"));
                    if (out.openedOk()) { out.setPosition (0); out.truncate(); png.writeImageToStream (self->createComponentSnapshot (self->getLocalBounds(), true, 2.0f), out); }
                }
                self->tabs.setCurrentTabIndex (0);
            });
        }
    }

    // Header: the QUALIA wordmark on the window's dark background, tabs below it.
    static constexpr int headerHeight = 64;

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff0d0a12));
        if (wordmark.isValid())
        {
            auto area = getLocalBounds().removeFromTop (headerHeight).reduced (16, 10).toFloat();
            g.drawImage (wordmark, area, juce::RectanglePlacement::xLeft | juce::RectanglePlacement::yMid
                                           | juce::RectanglePlacement::onlyReduceInSize);
        }
        // Which track this Qualia is on, as the coach names it; unnamed tracks show their code, so
        // a track the coach mentions by code can be found.
        auto label = getLocalBounds().removeFromTop (headerHeight).reduced (16, 0).removeFromRight (getWidth() / 2);
        g.setColour (juce::Colour (0xffd9c6ff));
        g.setFont (juce::FontOptions (16.0f, juce::Font::bold));
        g.drawText (shownName, label.removeFromTop (headerHeight / 2 + 6).withTrimmedTop (12), juce::Justification::bottomRight);
        g.setColour (juce::Colours::grey);
        g.setFont (juce::FontOptions (12.0f));
        g.drawText (shownSub, label, juce::Justification::topRight);
        g.setColour (juce::Colour (0xff9900ff).withAlpha (0.5f));
        g.fillRect (0, headerHeight - 1, getWidth(), 1);
    }

    ~Editor() override { owner.lastTab = tabs.getCurrentTabIndex(); }

    void timerCallback() override
    {
        owner.lastTab = tabs.getCurrentTabIndex();
        const auto name = owner.displayName();
        const auto sub = owner.isMain() ? juce::String ("Mix and coach")
                       : name.startsWith ("Unnamed") ? juce::String ("Type a name in the Session tab") : juce::String ("Track");
        if (name != shownName || sub != shownSub) { shownName = name; shownSub = sub; repaint (0, 0, getWidth(), headerHeight); }
    }

    void resized() override { tabs.setBounds (getLocalBounds().withTrimmedTop (headerHeight)); }

private:
    Processor& owner;
    juce::String shownName, shownSub;
    juce::Image wordmark;
    juce::TabbedComponent tabs { juce::TabbedButtonBar::TabsAtTop };
    ControlsView controls;
    SessionView session;
    TracksView tracks;
    CoachView coachView;
};

juce::AudioProcessorEditor* Processor::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
