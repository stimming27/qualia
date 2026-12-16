# Current product decisions

This brief incorporates the three-panel redesign and the later changes to style and capture. Use it for implementation when the original v0.3 PRD describes an earlier interaction.

## One song, four coaches

The project carries the artist, title, creative goal, optional direction, drafts, takes and saved decisions. The user can enter at any stage. Mixing Coach comes first for the native release.

| Coach | Left panel | Center panel | Right panel |
| --- | --- | --- | --- |
| Creative | Demo source, passage, musical direction | New tracks, instrument parts, rhythms, harmony, arrangement and contrasting styles | Develop an idea, change style, or ask what to play and where |
| Lyrics | Tone, writing focus, goal and references | Editable lyrics, word or passage selection, draft versions, undo | Suggest wording, rhyme or phrasing for the selected text |
| Mixing | Capture source, range, prompt, audio controls | Selected analysis, progress and actionable checklist | Explain the selected issue and offer another move |
| Mastering | Stereo source, range and intended sound | Final balance, dynamics, translation and level checks | Discuss tradeoffs and compare revisions |

Desktop keeps the three panels visible and independently scrollable. The phone layout stacks them with shortcuts. Changing coach preserves the song and restores coach-specific work. The selected recommendation or lyric passage establishes chat context.

## Musical direction

Use one optional **Style & references** field. A musician might enter “Organic song, acoustic guitar, large chorus. Keep the lead close. Reference the contrast between the verses and chorus in my favorite record.”

Allow descriptions, instruments, arrangement ideas, artist names and song titles. Use musical intent to prioritize advice. The same audio should yield the same measurements with or without a prompt. Leave genre unspecified by default. Avoid inferring that a named song has been heard or measured. Direct reference audio comparison belongs to a later phase.

## Capturing a pass

1. In Logic, use one Audio Unit on Stereo Out. The musician manages solos, groups and routing. Full Mix captures the output, Single Track captures one soloed source, Multiple Tracks captures a soloed combination, and Stem captures a group. Ask for instrument labels when relevant.
2. Let Logic's yellow Cycle area determine the passage. Arm for a complete pass at the left boundary, finish at the right boundary and avoid duplicating the next loop. With Cycle off, start at the playhead and finish on Stop.
3. Show the actual time range. Derive bars from available host timing. Use a matching marker name when reliable, otherwise generate a range label. Allow an optional override. Section names never gate capture.
4. Save the source, labels, project position, prompt, measured facts and recommendations as a take. Changing the next setup leaves the displayed take and conversation intact. A cancelled pass creates no take.
5. Compare the same musical passage. Check source identity and time alignment, including tempo changes, effect returns and master bus processing. Call out alignment issues when they affect interpretation.

## Coaching behavior

Each recommendation should identify the passage and evidence, explain the likely cause, offer a reversible change, and describe what to listen for. Prefer controls the user can find in Logic. Distinguish creative preferences from measurable issues. Suggest a targeted solo pass if the full mix is ambiguous.

Suggested items can be accepted, marked done or ignored. Support reopening and restoring. Keep saved suggestions available in history. A future verified status should require a comparable follow-up measurement. Future automatic application should be explicit and reversible.

## Implementation boundary

The export includes the four interactive modes, synthesized track selection, a draggable mock timeline, local history, a lyric editor, preset A/B mixes and scripted replies. The demo measures sample peaks. Its recommendations are chosen by rules and examples, including keywords from the prompt. Some feedback is recomputed from saved inputs when displayed.

Production still needs real input, calibrated DSP, reproducible analysis snapshots, native host integration, real coaching and evaluation. Store project decisions with the song. For future cloud explanations, send only agreed measurements, context and questions with consent. Keep local measurements usable offline.
