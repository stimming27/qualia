# Qualia plug-in (native spike)

The first native step of the implementation plan: one Audio Unit that runs on every track and on
Stereo Out in Logic Pro. It does not change the sound (gain stays at 0 dB unless you move it). It
answers the host questions the rest of the plan depends on:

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
- `Source/Plugin.cpp`: the Audio Unit and its window.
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
