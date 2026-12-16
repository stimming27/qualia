# Proposed first task — measure a real stereo mix

Status: implemented on the `phase-1-local-wav` branch. Measurement code is in `dist/measure.js`, the Mixing Coach source in `dist/local.js`, and the checks in `tests/`. Only uncompressed WAV is read, so samples and sample rate are exact; other formats get a clear message.

Give Mixing Coach a local WAV input alongside the synthesized demo. The user should be able to select a real bounce, listen to a passage, capture reproducible measurements and compare it with a revised bounce. This is a proposed development task for the exported project.

## Implementation

1. Add a Demo / Local WAV source choice to Mixing Coach settings. Decode the chosen file locally. Read the actual channel count, decoded sample rate and duration. Explain unsupported input or cancellation without losing the current take.
2. Reuse the timeline, transport, optional style field and checklist. Give an imported file a seconds-based range. Allow manual start and stop. Only show bars or section labels when timing data or a user label exists.
3. Analyze the exact requested samples. Separate measurement code from UI and transport. Return the sample interval, duration, channel count, per-channel sample peak and RMS in dBFS, and an overload indicator for samples at full scale. Identify silent ranges explicitly. Treat equal consecutive samples at full scale as evidence to inspect, without claiming the cause.
4. Store the results and a copy of the selected context with the take. Use a stable source identity and a revision relationship. Distinguish two files with the same name. Keep raw audio in memory. Let the user reopen measurements and reselect the file for playback after a reload.
5. Show deterministic feedback supported by the numbers. Label sample peak precisely. Leave loudness, true peak and instrument-specific conclusions for later analysis. Preserve the scripted demo separately.

## Acceptance checks

| Scenario | Expected result |
| --- | --- |
| Browser demo | The README smoke flow still works, including A/B and lyric selection. |
| One-second tone | At 48 kHz, a 1 kHz sine of amplitude 0.5 measures about −6.02 dBFS sample peak and −9.03 dBFS RMS. Use a 0.05 dB tolerance. |
| Silence | Show silence. Persist and reload a valid finite or nullable representation. |
| Unequal stereo | A silent right channel and active left channel produce different channel measurements. |
| Range selection | A loud transient outside the range has no effect. Include the first sample and exclude the endpoint. |
| Revisions | Lowering the whole signal by 3 dB lowers peak and RMS by 3 dB. Changing only the prompt preserves both values and the earlier take's text. |
| Recovery | Cancel, invalid data and a second load during decoding leave the selected take consistent. Loading an old demo session still works. |

Use generated fixtures for the measurement tests. Do not commit personal recordings. Document the commands and the browser checks that passed.

## Next milestone — native Logic capture

A proposed path is a small C++ Audio Unit using JUCE and CMake on a Mac with Xcode. Validate the framework choice and licensing before distribution. Start by proving one stereo insert can pass through audio unchanged, collect a selected passage and expose the measured sample peak. Keep allocation, file access, network calls and UI work off the audio rendering thread.

Test recording from mid-cycle, playback stops, looping, a moved playhead, tempo changes and reopening a project. Confirm what Logic supplies for cycle boundaries and musical position. Verify named marker availability separately. Use a manual label and time range when unavailable. Keep the browser implementation as an interaction reference.

For musical validation, use the PRD's controlled vocal-level experiment on the musician's own stems. A 3 dB vocal move does not imply a 3 dB change in the full mix.
