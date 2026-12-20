// A tiny stand-in host for the Qualia spike. It loads the installed Audio Unit twice in one
// process, names the instances like Logic does ("Vocal" and "Stereo Out"), plays a Cycle area
// three times at 120 bpm, then reopens one instance from its saved state. Results are read from
// the report files the instances write. This checks the plug-in before Hans tries it in Logic.
//   clang++ -std=c++20 -fobjc-arc plugin/tools/spike_host.mm -framework AudioToolbox \
//     -framework CoreFoundation -framework Foundation -o spike_host && ./spike_host
#import <AudioToolbox/AudioToolbox.h>
#import <Foundation/Foundation.h>
#include <cmath>
#include <cstdio>
#include <vector>
#include <unistd.h>

static const double rate = 48000.0, bpm = 120.0, spb = rate * 60.0 / bpm;
static const double cycleStartBeat = 4.0, cycleEndBeat = 8.0;
static double position = 0.0;     // host timeline sample of the block being rendered
static bool playing = true;

static OSStatus beatAndTempo (void*, Float64* beat, Float64* tempo)
{
    if (beat) *beat = position / spb;
    if (tempo) *tempo = bpm;
    return noErr;
}

static OSStatus musicalTime (void*, UInt32* deltaToNextBeat, Float32* num, UInt32* den, Float64* downbeat)
{
    const double beat = position / spb;
    if (deltaToNextBeat) *deltaToNextBeat = (UInt32) ((std::ceil (beat) - beat) * spb);
    if (num) *num = 4;
    if (den) *den = 4;
    if (downbeat) *downbeat = std::floor (beat / 4.0) * 4.0;
    return noErr;
}

static OSStatus transport2 (void*, Boolean* isPlaying, Boolean* isRecording, Boolean* changed, Float64* sample,
                            Boolean* cycling, Float64* cycleStart, Float64* cycleEnd)
{
    if (isPlaying) *isPlaying = playing;
    if (isRecording) *isRecording = false;
    if (changed) *changed = false;
    if (sample) *sample = position;
    if (cycling) *cycling = true;
    if (cycleStart) *cycleStart = cycleStartBeat;
    if (cycleEnd) *cycleEnd = cycleEndBeat;
    return noErr;
}

static OSStatus transport1 (void* u, Boolean* p, Boolean* c, Float64* s, Boolean* cy, Float64* cs, Float64* ce)
{
    return transport2 (u, p, nullptr, c, s, cy, cs, ce);
}

// Input: a 1 kHz sine at amplitude 0.5 (track) on both channels. Stereo Out hears it through a
// stand-in fader (mixGain), so a fader move is invisible to the track's own instance.
static float mixGain = 1.0f;
static OSStatus input (void* refCon, AudioUnitRenderActionFlags*, const AudioTimeStamp* ts, UInt32, UInt32 frames, AudioBufferList* io)
{
    for (UInt32 b = 0; b < io->mNumberBuffers; ++b)
    {
        auto* d = (float*) io->mBuffers[b].mData;
        for (UInt32 i = 0; i < frames; ++i)
            d[i] = (refCon != nullptr ? *(float*) refCon : 1.0f) * 0.5f * (float) std::sin (2.0 * M_PI * 1000.0 * (ts->mSampleTime + i) / rate);
    }
    return noErr;
}

static AudioUnit open (const char* name, CFPropertyListRef state = nullptr)
{
    AudioComponentDescription desc { kAudioUnitType_Effect, 'Qmix', 'Qual', 0, 0 };
    AudioComponent comp = AudioComponentFindNext (nullptr, &desc);
    if (! comp) { std::fprintf (stderr, "Qualia is not installed\n"); exit (1); }
    AudioUnit u = nullptr;
    AudioComponentInstanceNew (comp, &u);

    AudioStreamBasicDescription fmt {};
    fmt.mSampleRate = rate; fmt.mFormatID = kAudioFormatLinearPCM;
    fmt.mFormatFlags = (UInt32) kAudioFormatFlagsNativeFloatPacked | (UInt32) kAudioFormatFlagIsNonInterleaved;
    fmt.mBytesPerPacket = 4; fmt.mFramesPerPacket = 1; fmt.mBytesPerFrame = 4; fmt.mChannelsPerFrame = 2; fmt.mBitsPerChannel = 32;
    AudioUnitSetProperty (u, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &fmt, sizeof fmt);
    AudioUnitSetProperty (u, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &fmt, sizeof fmt);
    UInt32 maxFrames = 1024;
    AudioUnitSetProperty (u, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &maxFrames, sizeof maxFrames);

    HostCallbackInfo cb {};
    cb.beatAndTempoProc = beatAndTempo;
    cb.musicalTimeLocationProc = musicalTime;
    cb.transportStateProc = transport1;
    cb.transportStateProc2 = transport2;
    AudioUnitSetProperty (u, kAudioUnitProperty_HostCallbacks, kAudioUnitScope_Global, 0, &cb, sizeof cb);

    AURenderCallbackStruct in { input, std::strcmp (name, "Stereo Out") == 0 ? &mixGain : nullptr };
    AudioUnitSetProperty (u, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &in, sizeof in);

    if (state)
        AudioUnitSetProperty (u, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &state, sizeof state);
    AudioUnitInitialize (u);

    CFStringRef cf = CFStringCreateWithCString (nullptr, name, kCFStringEncodingUTF8);
    AudioUnitSetProperty (u, kAudioUnitProperty_ContextName, kAudioUnitScope_Global, 0, &cf, sizeof cf);
    CFRelease (cf);
    return u;
}

static void render (AudioUnit u, UInt32 frames)
{
    std::vector<float> l (frames), r (frames);
    struct { AudioBufferList list; AudioBuffer second; } abl {};
    abl.list.mNumberBuffers = 2;
    abl.list.mBuffers[0] = { 1, frames * 4, l.data() };
    abl.list.mBuffers[1] = { 1, frames * 4, r.data() };
    AudioTimeStamp ts {};
    ts.mSampleTime = position; ts.mFlags = kAudioTimeStampSampleTimeValid;
    AudioUnitRenderActionFlags flags = 0;
    if (OSStatus err = AudioUnitRender (u, &flags, &ts, 0, frames, &abl.list))
        std::fprintf (stderr, "render error %d\n", (int) err);
}

static void pump (double seconds)
{
    CFRunLoopRunInMode (kCFRunLoopDefaultMode, seconds, false);
}

int main()
{
    @autoreleasepool
    {
        NSString* folder = [@"~/Library/Application Support/Qualia/Spike/instances" stringByExpandingTildeInPath];
        // Reports from Logic may share this folder; only this process's instances are printed.
        const int myPid = (int) getpid();

        AudioUnit vocal = open ("Vocal"), out = open ("Stereo Out");
        // Render as an offline bounce does: faster than real time, so analysis must not drop audio.
        UInt32 offline = 1;
        for (AudioUnit u : { vocal, out })
            AudioUnitSetProperty (u, kAudioUnitProperty_OfflineRender, kAudioUnitScope_Global, 0, &offline, sizeof offline);
        pump (0.3);

        // Play the Cycle (beats 4 to 8, two seconds) three times; Logic-style split at the Cycle end.
        const double loopStart = cycleStartBeat * spb, loopEnd = cycleEndBeat * spb;
        position = loopStart;
        for (int wraps = 0; wraps < 3;)
        {
            UInt32 n = 512;
            if (position + n > loopEnd) n = (UInt32) (loopEnd - position);
            render (vocal, n);
            render (out, n);
            position += n;
            if (position >= loopEnd) { position = loopStart; ++wraps; }
        }
        playing = false;
        render (vocal, 512);
        render (out, 512);
        pump (3.0);   // the mix analysis starts 600 ms after a pass and runs in the background

        // Pull the stand-in vocal fader down 3 dB and play the Cycle twice more, then stop half a
        // second into a third time round, as a person does.
        mixGain = std::pow (10.0f, -3.0f / 20.0f);
        playing = true;
        position = loopStart;
        for (int wraps = 0; wraps < 3;)
        {
            UInt32 n = 512;
            if (position + n > loopEnd) n = (UInt32) (loopEnd - position);
            render (vocal, n);
            render (out, n);
            position += n;
            if (position >= loopEnd) { position = loopStart; ++wraps; }
            if (wraps == 2 && position >= loopStart + rate / 2) break;
        }
        playing = false;
        render (vocal, 512);
        render (out, 512);
        pump (3.0);   // the mix analysis starts 600 ms after a pass and runs in the background
        {
            NSString* sessionFolder = [@"~/Library/Application Support/Qualia/Spike/sessions" stringByExpandingTildeInPath];
            for (NSString* f in [[NSFileManager defaultManager] contentsOfDirectoryAtPath:sessionFolder error:nil])
            {
                NSString* path = [sessionFolder stringByAppendingPathComponent:f];
                NSDate* when = [[NSFileManager defaultManager] attributesOfItemAtPath:path error:nil][NSFileModificationDate];
                if ([when timeIntervalSinceNow] < -5 || [f hasSuffix:@"-history.json"] || ! [f hasSuffix:@".json"]) continue;
                NSDictionary* j = [NSJSONSerialization JSONObjectWithData:[NSData dataWithContentsOfFile:path] options:0 error:nil];
                std::printf ("\nMix analysis %s: compared=%d\n", [f UTF8String], [j[@"comparedWithPreviousPass"] intValue]);
                for (NSDictionary* c in j[@"changesSincePreviousPass"])
                    std::printf ("  change: %s, %s, %s dB\n", [c[@"name"] UTF8String], [c[@"what"] UTF8String], [[c[@"deltaDb"] description] UTF8String]);
            }
        }

        // Keep the reports from playback; reopening the vocal reuses its id and report file.
        NSString* played = [folder stringByAppendingString:@"-played"];
        [[NSFileManager defaultManager] removeItemAtPath:played error:nil];
        [[NSFileManager defaultManager] copyItemAtPath:folder toPath:played error:nil];
        std::printf ("Reports after playback: %s\n", [played UTF8String]);

        // Save the vocal instance and reopen it as a new instance, as Logic does with a project.
        CFPropertyListRef state = nullptr;
        UInt32 size = sizeof state;
        AudioUnitGetProperty (vocal, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &state, &size);
        AudioUnitUninitialize (vocal);
        AudioComponentInstanceDispose (vocal);
        AudioUnit reopened = open ("Vocal", state);
        // Reopen Stereo Out too: its saved state must bring back the last mix analysis.
        CFPropertyListRef outState = nullptr;
        size = sizeof outState;
        AudioUnitGetProperty (out, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &outState, &size);
        AudioUnitUninitialize (out);
        AudioComponentInstanceDispose (out);
        out = open ("Stereo Out", outState);
        pump (1.5);

        NSArray* files = [[NSFileManager defaultManager] contentsOfDirectoryAtPath:folder error:nil];
        for (NSString* f in files)
        {
            NSData* d = [NSData dataWithContentsOfFile:[folder stringByAppendingPathComponent:f]];
            NSDictionary* j = [NSJSONSerialization JSONObjectWithData:d options:0 error:nil];
            if ([j[@"pid"] intValue] != myPid)
                continue;
            std::printf ("\n%s  track=%s main=%d session=%s members=%d closing=%d restored=%s\n",
                         [f UTF8String], [j[@"trackName"] UTF8String], [j[@"main"] intValue], [j[@"session"] UTF8String],
                         [j[@"sessionMembers"] intValue], [j[@"closing"] intValue], [[j[@"restoredFromSave"] description] UTF8String]);
            std::printf ("  analyses kept %d, restored from save %d, analysed at %s\n", [j[@"analysesKept"] intValue],
                         [j[@"lastAnalysisRestoredFromSave"] intValue], [[j[@"lastAnalysisAt"] description] UTF8String]);
            std::printf ("  key timing %s\n", [[j[@"keyTiming"] description] UTF8String]);
            for (NSDictionary* p in j[@"passes"])
            {
                NSArray* ch = p[@"channels"];
                std::printf ("  pass %s complete=%d %lld..%lld  L peak %s RMS %s  R peak %s RMS %s\n",
                             [p[@"end"] UTF8String], [p[@"complete"] intValue],
                             [p[@"firstSample"] longLongValue], [p[@"endSample"] longLongValue],
                             [[ch[0][@"peakDb"] description] UTF8String], [[ch[0][@"rmsDb"] description] UTF8String],
                             [[ch[1][@"peakDb"] description] UTF8String], [[ch[1][@"rmsDb"] description] UTF8String]);
            }
        }
        AudioComponentInstanceDispose (out);
        AudioComponentInstanceDispose (reopened);
    }
    return 0;
}
