# Music Coach Studio

An editable browser prototype for a four-coach songwriting and recording assistant. The first production target is a Mixing Coach Audio Unit for Logic Pro on macOS.

## Start here

After unzipping, open the `music-coach` folder in Claude Code. On a Mac with the Claude Code CLI installed, you can also open Terminal in that folder and run:

```sh
claude
```

Paste this first request when you're ready to code.

> Read CLAUDE.md and docs/PRODUCT.md. Implement the local WAV milestone in docs/FIRST_TASK.md. Run the existing prototype first, preserve the demo mode and three-panel workflow, and verify the acceptance checks. Tell me what you tested and what still needs a Mac.

## Try the current version

Open `dist/index.html` directly for a quick look. For development, run this from the project root with Python 3 and open [localhost:5173](http://127.0.0.1:5173/).

```sh
python3 -m http.server 5173 --bind 127.0.0.1 --directory dist
```

Use Ctrl+C to stop the server. The prototype uses browser APIs and five local source files. There is no package installation or API key to configure.

1. In Mixing Coach, choose **Full Mix**. In **Style & references**, try “Organic song, large chorus, acoustic guitar.”
2. Select **Chorus** on the yellow ruler and choose **Listen**. One cycle takes eight seconds. Try **Reassess** if a take is already selected.
3. Accept an item, mark it done and ask the coach about another one. Change the range and confirm the previous take stays visible until the next capture.
4. Switch to Lyrics Coach, select “pretend,” request alternatives and undo a replacement.
5. Back in Mixing Coach, choose **Local WAV** and pick a WAV bounce. Set a range in seconds and choose **Listen**. The analysis shows sample peak and RMS per channel. Load a revised bounce of the same song and choose **Reassess** to compare the same range.

## Tests

```sh
node --test tests/*.test.cjs          # measurement and WAV reader
node tools/make-fixtures.cjs          # generated WAV files for browser checks
node tests/browser-check.mjs          # needs Playwright and Chrome, and the server above
```

## What's in the box

| Path | Purpose |
| --- | --- |
| `dist/` | Editable HTML, CSS and JavaScript. This is the source directory. |
| `tests/`, `tools/` | Measurement tests, browser checks and the fixture generator. |
| `CLAUDE.md` | Project guidance, commands and code map for Claude Code. |
| `docs/PRODUCT.md` | Current UX decisions, production direction and known limits. |
| `docs/FIRST_TASK.md` | Proposed first engineering ticket, test cases and follow-on Audio Unit work. |
| `docs/Music_Coach_Suite_PRD_v0.3.docx` | Earlier product brief and the original GAFUFA evaluation scenario. |

## Snapshot

Source matches the [private prototype](https://music-coach-studio-a6e93.remotehoopoe5.chatgpt.site), version 3, commit `250cf5fff3d655e640171a93e2384c262b71560e`. This is a standalone export. Edits stay local. Create a Git repository in this folder if you want version history.

“World on Fire” is the sample project title. Playback uses an original synthesized loop. The project includes a short sample lyric, scripted coaching and real sample-peak measurement of demo audio. The original song recording, personal browser history, native plug-in, live Logic connection and AI service are outside this snapshot.

Project data lives in browser storage at the address you use. Open the same local address and port to return to your work. Changing addresses or opening the HTML file directly can show a separate session.
