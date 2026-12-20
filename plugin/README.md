# Qualia plug-in

One Audio Unit that runs on every track and on Stereo Out in Logic Pro.

## Track processor (Phase 3)

Signal flow: input gain, high-pass, low shelf, three bells, high shelf, de-esser, compressor,
ducker, width, pan. Any EQ band can be dynamic (it cuts by up to its range as its detector
rises, 2:1 above threshold) and can be keyed from another track. The ducker is always keyed.
At default settings the plug-in is bit-exact pass-through, and latency is zero (minimum-phase
biquads, no look-ahead). Parameter changes ramp in over about 20 ms.

Cross-track keys travel through the shared session, not through Logic's sidechain: after each
block every instance publishes its level, broadband and in six bands (60 Hz to 12 kHz), with
the host position where the block ends. A track whose key source is another track reads those
levels; a key that is more than one long buffer old, or from a track Logic is not processing,
counts as silent. Choose the key track in the Session tab. Parameter ids are stable for the
agent (Phase 5); see `Source/Params.h`.

## Host questions (Phase 2)

Answered in Logic Pro 13 on 2026-12-20: all instances share one process and session, every
instance gets its track name (also after a rename), Cycle boundaries arrive exactly, Logic does
not split blocks at the Cycle end, does not process plug-ins on empty tracks, does not undo
changes a plug-in makes itself, and reports Cycle off during an offline bounce. Measurements
matched a Normalize-off bounce exactly. The diagnostics stay in the Session tab:

| Question | How the spike answers it |
| --- | --- |
| Do all Qualia instances in a project share one process? | Each window shows the process id and how many Qualia instances share its session. |
| Can each instance learn its track name, also after a rename? | The window shows the name Logic sends and counts updates. An instance on Stereo Out calls itself main. |
| Does Logic report the yellow Cycle area reliably? | Cycle on/off, loop points in beats, tempo and position; every pass is marked complete or partial. |
| Do all instances capture the same pass? | Each pass records its first and end host sample, so passes can be matched across tracks. |
| Would a cross-track key arrive in time? | Each instance publishes where its newest block ends; the others count how often it already covers their block, in playback and in an offline bounce. |
| Does Logic record changes the plug-in makes itself? | "Gain +1 dB" changes the Gain parameter from inside Qualia as a host gesture. Check Cmd-Z and automation. |
| Does reopening the project restore each instance? | The saved state carries the instance id; the window says "reopened". |

Measurement (sample peak, RMS and full-scale runs per channel) follows `dist/measure.js`,
`MEASURE_VERSION` 1. It measures the input of the plug-in, before the gain stage.

## Files

- `Source/Measure.h`, `Source/Capture.h`: measurement and Cycle capture, plain C++ without JUCE.
- `Source/Session.h`: the shared in-memory session (`juce::SharedResourcePointer`) and key slots.
- `Source/Dsp.h`: the track processor, plain C++ without JUCE.
- `Source/Params.h`: parameter ids, ranges and defaults.
- `Source/Plugin.cpp`: the Audio Unit and its window.
- `tests/processor_check.cpp`: pass-through, latency, EQ shapes, compressor, dynamic and keyed
  bands, de-esser, ducker, width, pan, click-free changes and CPU cost.
- `tests/spike_check.cpp`: the FIRST_TASK measurement checks plus scripted host transports
  (split and wrapping Cycle ends, mid-cycle start, playhead jumps, Cycle off).
- `tools/spike_host.mm`: a stand-in host that loads the installed plug-in twice in one process,
  names the instances like Logic, plays a Cycle three times and reopens one instance from its state.
- `tools/summarize_reports.py`: reads the report files and answers the questions above.

## Build and install

Needs the toolchain from `~/Desktop/Qualia/toolchain` (JUCE 9 and CMake, outside this repository).

```bash
plugin/build.sh
```

It builds into `~/Desktop/Qualia/build`, runs the checks, signs ad hoc, installs
`~/Library/Audio/Plug-Ins/Components/Qualia.component` and runs `auval -v aufx Qmix Qual`.
In Logic: Audio FX > Audio Units > Qualia > Qualia.

## Reports

Every instance writes `~/Library/Application Support/Qualia/Spike/instances/<id>.json` twice a
second while it is open, and keeps the last one when it closes. Clear the folder before a test run,
then run:

```bash
python3 plugin/tools/summarize_reports.py
```

## Phase 4: measuring the whole mix (in progress)

- Every instance hands its processed audio to one shared analysis thread (`Session.h`), through a
  lock-free ring per instance. In real time a full ring drops audio and counts it
  (`analysisDroppedSamples`); in an offline bounce the audio thread waits instead.
- `Analysis.h` cuts audio into 100 ms frames on the host timeline, so frames from every track line
  up. Per frame: K-weighted energy (BS.1770), sample and true peak (4x), 24 critical bands, stereo
  sums. From frames: integrated loudness, loudness range, max short-term and momentary loudness,
  crest factor, correlation, side-to-mid, sibilance, masking between every pair of tracks, each
  track's estimated gain into the mix (non-negative least squares on the mix's bands), and what
  changed since the previous pass over the same area.
- When a pass over the Cycle finishes, the Stereo Out instance analyses every track's frames for
  that pass and writes `~/Library/Application Support/Qualia/Spike/sessions/<id>.json`. The latest
  analysis is saved with the project and comes back on reopen.
- Track names: Logic does not send a name to every instance. The name used is Logic's, else one
  typed in the Session tab, else the one saved with the project (`nameSource` in the report).
- `tests/analysis_check.cpp` checks loudness against EBU test signals, true peak, bands, frame
  alignment, masking, gain recovery and the hidden 3 dB vocal drop in a synthetic song.

## Phase 5: the coach (in progress)

- The Qualia on Stereo Out has a Coach tab: a chat, the proposed change set, and Apply, Reject
  and Undo last set. Every instance reports its settings with ranges (`settings` in its report)
  and can be set from the main instance (`Member::setParameter`, message thread only).
- `agent/agent_server.py` (build.sh installs it in `~/Library/Application Support/Qualia/coach-service/`;
  the plug-in starts it, detached, when it does not answer; or start it with `agent/start-coach.command`; 127.0.0.1:8001)
  reads the latest mix analysis and the instance reports from disk, asks Claude (Opus 5.5,
  Messages API with two tools, `get_track` and `propose_change_set`), and checks hard limits
  before a set is offered: no changes to Stereo Out, at most 10 changes, gains at most 6 dB per
  set, EQ within +/-12 dB, frequencies at most two octaves, high-pass at most 400 Hz, ratio at
  most 8:1. It uses the same Keychain key as the browser coach and only the standard library.
- After an applied set and one more full loop, the plug-in asks the service to compare the pass
  before with the pass after against what the set expected, and shows the answer.
- The conversation and every change set (with the values needed to undo it) are saved with the
  project, so Undo works after reopening.
- Proposals and a log are kept in `~/Library/Application Support/Qualia/Spike/coach/`.
