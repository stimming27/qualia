#!/usr/bin/env python3
"""Reads the Qualia spike report files and answers the Phase 2 host questions.

Usage: python3 plugin/tools/summarize_reports.py [report folder]
Default folder: ~/Library/Application Support/Qualia/Spike/instances
"""
import json
import sys
from collections import defaultdict
from pathlib import Path

folder = Path(sys.argv[1]) if len(sys.argv) > 1 else Path.home() / "Library/Application Support/Qualia/Spike/instances"
reports = []
for f in sorted(folder.glob("*.json")):
    try:
        reports.append(json.loads(f.read_text()))
    except (OSError, ValueError) as e:
        print(f"skipped {f.name}: {e}")

# Each instance keeps its last report after it closes. Clear the folder before a test run.
live = reports
print(f"{len(reports)} reports\n")

for r in reports:
    key = r.get("keyTiming", {})
    print(f"- {r.get('trackName') or '(no name)':<20} {'main ' if r.get('main') else 'track'} "
          f"pid {r.get('pid')} session {r.get('session')} members {r.get('sessionMembers')} "
          f"host {r.get('hostProcess')!r}")
    print(f"    {r.get('sampleRate')} Hz, block {r.get('lastBlock')}/{r.get('maxBlock')}, cycle {'on' if r.get('cycleOn') else 'off'} "
          f"{r.get('loopStartPpq')}..{r.get('loopEndPpq')} beats, {r.get('bpm')} bpm, "
          f"realtime blocks {r.get('realtimeBlocks')}, offline blocks {r.get('offlineBlocks')}")
    print(f"    names received {r.get('nameUpdates')}, reopened from save {r.get('restoredFromSave') or 'no'}, "
          f"gain {r.get('gainDb')} dB, changed by Qualia {r.get('pluginGainChanges')}x")
    print(f"    cycle end at block edge {r.get('cycleEndsAtBlockEdge')}, inside block {r.get('cycleEndsInsideBlock')}; "
          f"key: {key.get('ready')} in time, {key.get('late')} late (worst {key.get('maxLateSamples')} samples), {key.get('stale')} stale")
    for p in r.get("passes", [])[-4:]:
        ch = "  ".join(f"peak {c.get('peakDb')} RMS {c.get('rmsDb')}" for c in p.get("channels", []))
        print(f"    pass {p['kind']:<5} {'complete' if p['complete'] else 'partial ':<8} {p['end']:<14} "
              f"{p['firstSample']}..{p['endSample']}{' offline' if p.get('offline') else ''}  {ch}")

print("\nPhase 2 questions")
pids = {r.get("pid") for r in live}
sessions = {r.get("session") for r in live}
print(f"- One process for every open instance: {'yes' if len(pids) == 1 else 'no'} ({len(pids)} process ids)")
print(f"- One shared session: {'yes' if len(sessions) == 1 and all(r.get('sessionMembers') == len(live) for r in live) else 'no'}")
print(f"- Track names received: {sum(1 for r in live if r.get('trackName'))} of {len(live)}")
print(f"- Main instance found: {', '.join(r['trackName'] for r in live if r.get('main')) or 'none'}")

complete = defaultdict(list)
for r in live:
    for p in r.get("passes", []):
        if p.get("complete"):
            complete[(p["firstSample"], p["endSample"], bool(p.get("offline")))].append(r.get("trackName") or r.get("id"))
for (first, end, offline), names in sorted(complete.items()):
    print(f"- Complete pass {first}..{end}{' (offline bounce)' if offline else ''}: captured by {len(set(names))} of {len(live)} instances")
