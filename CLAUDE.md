# Music Coach Studio

Read `docs/PRODUCT.md` for the current decisions. The Word document is historical. Follow the user's chosen task. If asked to start development without a more specific task, use `docs/FIRST_TASK.md`.

## Working locally

- Serve the prototype from this directory with `python3 -m http.server 5173 --bind 127.0.0.1 --directory dist`. Open `http://127.0.0.1:5173/`.
- Check edits with `node --check` on every script in `dist/` when Node is available.
- Run the measurement tests with `node --test tests/*.test.cjs`. They generate their own fixtures.
- For browser checks, run `node tools/make-fixtures.cjs` (writes WAV files to the ignored `fixtures/` folder), serve `dist/` on port 5173, then run `node tests/browser-check.mjs`. It needs Playwright and Chrome; set `PLAYWRIGHT_MODULE` and `CHROME` if they are not installed locally. `OLD_STATE` can point at a saved `music-coach-v4` value to check that older sessions still load.
- There is no build step. The editable source is in `dist/`. Keep that folder tracked. The static HTML also opens directly.
- Before finishing a UI change, exercise the affected path at desktop and phone widths. Verify actual interactions and report what you ran. Use the smoke flow in README.md.

## Native plug-in

- `plugin/` holds the JUCE Audio Unit spike for Logic Pro (one instance per track plus Stereo Out). Read `plugin/README.md`. Build, check and install with `plugin/build.sh`; the toolchain and build output live outside the repository in `~/Desktop/Qualia/`.
- Keep `plugin/Source/Measure.h` in step with `dist/measure.js`. Audio-thread code must not allocate, lock or touch files.

## Code map

- `dist/index.html` contains the shell, shared controls, base styles and script tags. `dist/studio.css` adds layout and control styles.
- Scripts share one browser scope. Load order is `audio.js`, `capture.js`, `measure.js`, `local.js`, then `app.js`. Inline event handlers refer to globally defined functions. Preserve those connections when refactoring.
- `audio.js` creates the synthesized stems, mixes the demo, runs Web Audio playback, measures sample peak and draws the waveform. Its 24 kHz rate, two-second bars and fixed arrangement are demo assumptions.
- `capture.js` manages ranges, marker labels, the shared prompt, pass boundaries and history. Start with `beginPass`, `finishPass`, `saveTake` and `samePass`.
- `measure.js` holds pure measurement code with no DOM access: the WAV reader, `measureRange` (exact sample interval, first sample included, endpoint excluded; per-channel sample peak, RMS and full-scale runs) and `measurementFeedback`. It also loads in Node for tests. Bump `MEASURE_VERSION` when results would change.
- `local.js` adds the Local WAV source to Mixing Coach: file loading with a SHA-256 source identity, revision links, the seconds-based range, and local takes. Raw audio stays in memory; only metadata and measurements are saved.
- `app.js` owns state, the four coach views, checklist, history, lyrics editor and scripted guidance. The entry point is `switchCoach(coach)`. `suggestions`, `guidance` and `lyricOptions` are examples.
- The localStorage key is `music-coach-v4`. Read existing entries safely. New fields need defaults. Save immutable input snapshots per take and keep user actions attached to their take.

## Product constraints

- Preserve the common desktop layout. Settings stay left, work stays center, conversational help stays right. Keep visible results stable while the next capture is being configured.
- Keep the optional free-text direction shared across coaches. Snapshot it with each take. An empty prompt is valid. Reference titles are text until reference audio is explicitly provided.
- Keep sample feedback clearly identified. Ground technical findings in measurements. A Stereo Out capture is one combined signal. Request comparable solo passes before attributing a conflict to specific instruments.
- Keep playback files and raw samples local. Avoid storing large buffers in localStorage. Keep credentials out of browser code and source control.
- The first production target is macOS Logic Pro, one insert on Stereo Out. Keep native transport integration separate from browser demo timing. Treat marker-name access as an open question for host testing.
- The musician decides what to apply. An accepted suggestion, a manual completion and a verified change are distinct events.
