// One analysed pass over the Cycle area, as the main instance sees it: every track's summary,
// the masking conflicts, each track's estimated level in the mix, and what changed since the
// previous pass over the same area. Converts to and from JSON for the report file, the saved
// project state, and later the agent.
#pragma once

#include <juce_core/juce_core.h>
#include "Analysis.h"

namespace qualia
{

struct PassAnalysis
{
    int64_t firstSample = 0, endSample = 0;
    double sampleRate = 0;
    bool offline = false;
    int version = analysis::analysisVersion;      // how bands were measured; restored analyses keep theirs
    juce::String analysedAt;
    std::vector<analysis::TrackSummary> tracks;   // includes the mix (main)
    std::vector<analysis::Conflict> conflicts;
    std::vector<analysis::Contribution> contributions;
    double contributionFitError = 0;
    std::vector<analysis::Change> changes;        // against the previous pass over the same area
    int comparedWithPass = 0;                     // 1 when changes were computed

    const analysis::TrackSummary* mix() const
    {
        for (const auto& t : tracks) if (t.main) return &t;
        return nullptr;
    }
};

namespace json
{
inline juce::var num (double v, double scale = 100.0)
{
    return v <= -199.0 ? juce::var() : juce::var (std::round (v * scale) / scale);
}
inline double get (const juce::var& o, const char* key, double fallback = -200.0)
{
    const auto v = o.getProperty (key, {});
    return v.isVoid() ? fallback : (double) v;
}
inline std::string str (const juce::var& o, const char* key) { return o.getProperty (key, {}).toString().toStdString(); }

inline juce::var toVar (const PassAnalysis& a)
{
    using namespace analysis;
    auto* o = new juce::DynamicObject();
    o->setProperty ("analysisVersion", a.version);
    o->setProperty ("firstSample", (juce::int64) a.firstSample);
    o->setProperty ("endSample", (juce::int64) a.endSample);
    o->setProperty ("sampleRate", a.sampleRate);
    o->setProperty ("seconds", a.sampleRate > 0 ? juce::var ((double) (a.endSample - a.firstSample) / a.sampleRate) : juce::var());
    o->setProperty ("offline", a.offline);
    o->setProperty ("analysedAt", a.analysedAt);

    juce::Array<juce::var> bands;
    for (int b = 0; b < numBands; ++b) bands.add (bandCentre[b]);
    o->setProperty ("bandCentresHz", bands);

    juce::Array<juce::var> tracks;
    for (const auto& t : a.tracks)
    {
        auto* x = new juce::DynamicObject();
        x->setProperty ("id", juce::String (t.id));
        x->setProperty ("name", juce::String (t.name));
        x->setProperty ("main", t.main);
        x->setProperty ("frames", t.frames);
        x->setProperty ("activeFrames", t.activeFrames);
        x->setProperty ("integratedLufs", num (t.loud.integrated));
        x->setProperty ("loudnessRangeLu", num (t.loud.range));
        x->setProperty ("maxShortTermLufs", num (t.loud.maxShortTerm));
        x->setProperty ("maxMomentaryLufs", num (t.loud.maxMomentary));
        x->setProperty ("samplePeakDb", num (t.samplePeakDb));
        x->setProperty ("truePeakDb", num (t.truePeakDb));
        x->setProperty ("rmsDb", num (t.rmsDb));
        x->setProperty ("crestDb", num (t.crestDb));
        x->setProperty ("correlation", num (t.correlation, 1000.0));
        x->setProperty ("sideToMidDb", num (t.sideToMidDb));
        x->setProperty ("sibilanceDb", num (t.sibilanceDb));
        x->setProperty ("bus", t.bus);
        juce::Array<juce::var> holds;
        for (const auto& h : t.holds) holds.add (juce::String (h));
        x->setProperty ("holds", holds);
        juce::Array<juce::var> bd;
        for (int b = 0; b < numBands; ++b) bd.add (num (t.bandDb[b], 10.0));
        x->setProperty ("bandDb", bd);
        tracks.add (juce::var (x));
    }
    o->setProperty ("tracks", tracks);

    juce::Array<juce::var> conflicts;
    for (const auto& c : a.conflicts)
    {
        auto* x = new juce::DynamicObject();
        x->setProperty ("target", juce::String (c.target));
        x->setProperty ("targetId", juce::String (c.targetId));
        x->setProperty ("masker", juce::String (c.masker));
        x->setProperty ("maskerId", juce::String (c.maskerId));
        x->setProperty ("lowHz", std::round (c.lowHz));
        x->setProperty ("highHz", std::round (c.highHz));
        x->setProperty ("shareOfTime", num (c.share));
        x->setProperty ("excessDb", num (c.excessDb, 10.0));
        x->setProperty ("fromSeconds", a.sampleRate > 0 ? num ((double) c.firstFrame * 0.1 - (double) a.firstSample / a.sampleRate) : juce::var());
        x->setProperty ("toSeconds", a.sampleRate > 0 ? num ((double) (c.lastFrame + 1) * 0.1 - (double) a.firstSample / a.sampleRate) : juce::var());
        x->setProperty ("score", num (c.score));
        conflicts.add (juce::var (x));
    }
    o->setProperty ("conflicts", conflicts);

    juce::Array<juce::var> contrib;
    for (const auto& c : a.contributions)
    {
        auto* x = new juce::DynamicObject();
        x->setProperty ("id", juce::String (c.id));
        x->setProperty ("name", juce::String (c.name));
        x->setProperty ("feeds", juce::String (c.parentName));
        x->setProperty ("feedsId", juce::String (c.parentId));
        x->setProperty ("gainDb", num (c.gainDb));
        x->setProperty ("shareDb", num (c.shareDb));
        x->setProperty ("noiseDb", num (c.noiseDb));
        contrib.add (juce::var (x));
    }
    o->setProperty ("contributions", contrib);
    o->setProperty ("contributionFitError", num (a.contributionFitError, 1000.0));

    juce::Array<juce::var> changes;
    for (const auto& c : a.changes)
    {
        auto* x = new juce::DynamicObject();
        x->setProperty ("id", juce::String (c.id));
        x->setProperty ("name", juce::String (c.name));
        x->setProperty ("what", juce::String (c.what));
        x->setProperty ("deltaDb", num (c.deltaDb));
        changes.add (juce::var (x));
    }
    o->setProperty ("changesSincePreviousPass", changes);
    o->setProperty ("comparedWithPreviousPass", a.comparedWithPass == 1);
    return juce::var (o);
}

// Reads back what comparisons need (summaries and contributions), for a reopened project.
inline PassAnalysis fromVar (const juce::var& v)
{
    using namespace analysis;
    PassAnalysis a;
    a.firstSample = (juce::int64) v.getProperty ("firstSample", 0);
    a.endSample = (juce::int64) v.getProperty ("endSample", 0);
    a.sampleRate = (double) v.getProperty ("sampleRate", 0.0);
    a.offline = (bool) v.getProperty ("offline", false);
    a.analysedAt = v.getProperty ("analysedAt", {}).toString();
    a.version = (int) v.getProperty ("analysisVersion", 1);
    a.contributionFitError = get (v, "contributionFitError", 0);
    if (auto* arr = v.getProperty ("tracks", {}).getArray())
        for (const auto& x : *arr)
        {
            analysis::TrackSummary t;
            t.id = str (x, "id"); t.name = str (x, "name"); t.main = (bool) x.getProperty ("main", false);
            t.loud.integrated = get (x, "integratedLufs"); t.loud.range = get (x, "loudnessRangeLu", 0);
            t.truePeakDb = get (x, "truePeakDb"); t.samplePeakDb = get (x, "samplePeakDb");
            // Everything else too: the coach compares bands and levels with this pass after a reopen.
            t.frames = (int) x.getProperty ("frames", 0); t.activeFrames = (int) x.getProperty ("activeFrames", 0);
            t.loud.maxShortTerm = get (x, "maxShortTermLufs"); t.loud.maxMomentary = get (x, "maxMomentaryLufs");
            t.rmsDb = get (x, "rmsDb"); t.crestDb = get (x, "crestDb", 0);
            t.correlation = get (x, "correlation", 1); t.sideToMidDb = get (x, "sideToMidDb");
            t.sibilanceDb = get (x, "sibilanceDb");
            t.bus = (bool) x.getProperty ("bus", false);
            if (auto* hs = x.getProperty ("holds", {}).getArray())
                for (const auto& h : *hs) t.holds.push_back (h.toString().toStdString());
            if (auto* bd = x.getProperty ("bandDb", {}).getArray())
                for (int b = 0; b < numBands && b < bd->size(); ++b) t.bandDb[b] = (double) (*bd)[b];
            a.tracks.push_back (t);
        }
    if (auto* arr = v.getProperty ("conflicts", {}).getArray())
        for (const auto& x : *arr)
        {
            analysis::Conflict c;
            c.target = str (x, "target"); c.masker = str (x, "masker");
            c.targetId = str (x, "targetId"); c.maskerId = str (x, "maskerId");
            c.lowHz = get (x, "lowHz", 0); c.highHz = get (x, "highHz", 0);
            c.share = get (x, "shareOfTime", 0); c.excessDb = get (x, "excessDb", 0);
            a.conflicts.push_back (c);
        }
    if (auto* arr = v.getProperty ("contributions", {}).getArray())
        for (const auto& x : *arr)
        {
            analysis::Contribution c;
            c.id = str (x, "id"); c.name = str (x, "name");
            c.parentId = x.hasProperty ("feedsId") ? str (x, "feedsId") : std::string ("mix");
            c.parentName = x.hasProperty ("feeds") ? str (x, "feeds") : std::string ("the mix");
            c.gainDb = get (x, x.hasProperty ("gainDb") ? "gainDb" : "gainIntoMixDb");
            c.shareDb = get (x, x.hasProperty ("shareDb") ? "shareDb" : "shareOfMixDb");
            c.noiseDb = get (x, "noiseDb", 0);
            a.contributions.push_back (c);
        }
    return a;
}
} // namespace json

} // namespace qualia
