// The processor's parameters: stable ids (the agent will address them in Phase 5), ranges and
// defaults, and how they fill qualia::Settings each block.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "Dsp.h"

namespace qualia::params
{

inline const char* bandName (int b)
{
    static const char* names[] = { "Low shelf", "Bell 1", "Bell 2", "Bell 3", "High shelf" };
    return names[b];
}

inline juce::String bandId (int b, const char* field) { return "b" + juce::String (b) + field; }

inline juce::NormalisableRange<float> freqRange (float lo, float hi)
{
    juce::NormalisableRange<float> r (lo, hi, 1.0f);
    r.setSkewForCentre (std::sqrt (lo * hi));
    return r;
}

inline juce::NormalisableRange<float> timeRange (float lo, float hi, float centre)
{
    juce::NormalisableRange<float> r (lo, hi, 0.1f);
    r.setSkewForCentre (centre);
    return r;
}

inline juce::AudioProcessorValueTreeState::ParameterLayout layout()
{
    using namespace juce;
    AudioProcessorValueTreeState::ParameterLayout l;
    const auto db = AudioParameterFloatAttributes().withLabel ("dB");
    const auto hz = AudioParameterFloatAttributes().withLabel ("Hz");
    const auto ms = AudioParameterFloatAttributes().withLabel ("ms");
    auto add = [&] (const String& id, const String& name, NormalisableRange<float> range, float def,
                    AudioParameterFloatAttributes attr = {})
    {
        l.add (std::make_unique<AudioParameterFloat> (ParameterID { id, 1 }, name, range, def, attr));
    };
    auto toggle = [&] (const String& id, const String& name, bool def = false)
    {
        l.add (std::make_unique<AudioParameterBool> (ParameterID { id, 1 }, name, def));
    };

    const Settings d;
    add ("inGain", "Input gain", { -24.0f, 24.0f, 0.01f }, d.inputGainDb, db);
    add ("pan", "Pan", { -1.0f, 1.0f, 0.01f }, d.pan);
    add ("width", "Width", { 0.0f, 2.0f, 0.01f }, d.width);

    toggle ("hpOn", "High-pass on");
    add ("hpFreq", "High-pass frequency", freqRange (20.0f, 1000.0f), d.highPassHz, hz);

    for (int b = 0; b < 5; ++b)
    {
        const String n = bandName (b);
        const auto& bd = d.bands[b];
        add (bandId (b, "Freq"), n + " frequency", freqRange (20.0f, 20000.0f), bd.freq, hz);
        add (bandId (b, "Gain"), n + " gain", { -18.0f, 18.0f, 0.01f }, bd.gainDb, db);
        add (bandId (b, "Q"), n + " Q", NormalisableRange<float> (0.1f, 18.0f, 0.01f, 0.4f), bd.q);
        toggle (bandId (b, "Dyn"), n + " dynamic");
        add (bandId (b, "DynThr"), n + " dynamic threshold", { -80.0f, 0.0f, 0.1f }, bd.dynThresholdDb, db);
        add (bandId (b, "DynRange"), n + " dynamic range", { -18.0f, 0.0f, 0.1f }, bd.dynRangeDb, db);
        toggle (bandId (b, "Keyed"), n + " keyed from other track");
    }

    toggle ("deessOn", "De-esser on");
    add ("deessFreq", "De-esser frequency", freqRange (2000.0f, 16000.0f), d.deEsserHz, hz);
    add ("deessThr", "De-esser threshold", { -80.0f, 0.0f, 0.1f }, d.deEsserThresholdDb, db);
    add ("deessRange", "De-esser range", { -18.0f, 0.0f, 0.1f }, d.deEsserRangeDb, db);

    toggle ("compOn", "Compressor on");
    add ("compThr", "Compressor threshold", { -60.0f, 0.0f, 0.1f }, d.compThresholdDb, db);
    add ("compRatio", "Compressor ratio", NormalisableRange<float> (1.0f, 20.0f, 0.01f, 0.4f), d.compRatio);
    add ("compAttack", "Compressor attack", timeRange (0.1f, 200.0f, 10.0f), d.compAttackMs, ms);
    add ("compRelease", "Compressor release", timeRange (5.0f, 2000.0f, 120.0f), d.compReleaseMs, ms);
    add ("compKnee", "Compressor knee", { 0.0f, 24.0f, 0.1f }, d.compKneeDb, db);
    add ("compMakeup", "Compressor makeup", { -12.0f, 24.0f, 0.01f }, d.compMakeupDb, db);

    toggle ("duckOn", "Ducker on (keyed)");
    add ("duckThr", "Ducker threshold", { -80.0f, 0.0f, 0.1f }, d.duckThresholdDb, db);
    add ("duckDepth", "Ducker depth", { -18.0f, 0.0f, 0.1f }, d.duckDepthDb, db);
    add ("duckAttack", "Ducker attack", timeRange (1.0f, 200.0f, 15.0f), d.duckAttackMs, ms);
    add ("duckRelease", "Ducker release", timeRange (10.0f, 2000.0f, 200.0f), d.duckReleaseMs, ms);
    return l;
}

// Cached raw parameter pointers, read on the audio thread.
struct Bindings
{
    explicit Bindings (juce::AudioProcessorValueTreeState& s)
    {
        auto p = [&] (const juce::String& id) { auto* v = s.getRawParameterValue (id); jassert (v != nullptr); return v; };
        inGain = p ("inGain"); pan = p ("pan"); width = p ("width");
        hpOn = p ("hpOn"); hpFreq = p ("hpFreq");
        for (int b = 0; b < 5; ++b)
        {
            band[b].freq = p (bandId (b, "Freq")); band[b].gain = p (bandId (b, "Gain")); band[b].q = p (bandId (b, "Q"));
            band[b].dyn = p (bandId (b, "Dyn")); band[b].thr = p (bandId (b, "DynThr"));
            band[b].range = p (bandId (b, "DynRange")); band[b].keyed = p (bandId (b, "Keyed"));
        }
        deessOn = p ("deessOn"); deessFreq = p ("deessFreq"); deessThr = p ("deessThr"); deessRange = p ("deessRange");
        compOn = p ("compOn"); compThr = p ("compThr"); compRatio = p ("compRatio"); compAttack = p ("compAttack");
        compRelease = p ("compRelease"); compKnee = p ("compKnee"); compMakeup = p ("compMakeup");
        duckOn = p ("duckOn"); duckThr = p ("duckThr"); duckDepth = p ("duckDepth");
        duckAttack = p ("duckAttack"); duckRelease = p ("duckRelease");
    }

    Settings read() const noexcept
    {
        Settings s;
        s.inputGainDb = *inGain; s.pan = *pan; s.width = *width;
        s.highPassOn = *hpOn > 0.5f; s.highPassHz = *hpFreq;
        for (int b = 0; b < 5; ++b)
            s.bands[b] = { band[b].freq->load(), band[b].gain->load(), band[b].q->load(), *band[b].dyn > 0.5f,
                           band[b].thr->load(), band[b].range->load(), *band[b].keyed > 0.5f };
        s.deEsserOn = *deessOn > 0.5f; s.deEsserHz = *deessFreq; s.deEsserThresholdDb = *deessThr; s.deEsserRangeDb = *deessRange;
        s.compOn = *compOn > 0.5f; s.compThresholdDb = *compThr; s.compRatio = *compRatio; s.compAttackMs = *compAttack;
        s.compReleaseMs = *compRelease; s.compKneeDb = *compKnee; s.compMakeupDb = *compMakeup;
        s.duckOn = *duckOn > 0.5f; s.duckThresholdDb = *duckThr; s.duckDepthDb = *duckDepth;
        s.duckAttackMs = *duckAttack; s.duckReleaseMs = *duckRelease;
        return s;
    }

    using P = std::atomic<float>*;
    P inGain, pan, width, hpOn, hpFreq;
    struct Band { P freq, gain, q, dyn, thr, range, keyed; } band[5];
    P deessOn, deessFreq, deessThr, deessRange;
    P compOn, compThr, compRatio, compAttack, compRelease, compKnee, compMakeup;
    P duckOn, duckThr, duckDepth, duckAttack, duckRelease;
};

} // namespace qualia::params
