#!/usr/bin/env python3
"""Qualia coach: the Phase 5 agent service for the Logic plug-in.

The Qualia on Stereo Out sends the musician's message here. This service reads what the
plug-ins wrote to disk (the latest mix analysis and every instance's settings), asks Claude,
and returns a reply and possibly one proposed change set. Claude can only propose changes to
Qualia's own settings, within hard limits checked here. Nothing is applied until the musician
presses Apply in the plug-in, and every applied set can be undone there.

Run:  python3 plugin/agent/agent_server.py        (listens on 127.0.0.1:8001)
Key:  the same as the browser coach: macOS Keychain service "qualia-anthropic", or ANTHROPIC_API_KEY.
Standard library only, like server.py, so there is nothing to install.
"""
import glob
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

PORT = int(os.environ.get("QUALIA_COACH_PORT", "8001"))
MODEL = "claude-opus-5-5"
API = os.environ.get("ANTHROPIC_BASE_URL", "https://api.anthropic.com").rstrip("/") + "/v1"
SERVICE = os.environ.get("QUALIA_KEYCHAIN_SERVICE", "qualia-anthropic")
DATA = os.path.expanduser(os.environ.get("QUALIA_DATA", "~/Library/Application Support/Qualia/Spike"))
COACH_DIR = os.path.join(DATA, "coach")
MAX_BODY = 60_000_000   # attachments: up to 8 screenshots or PDFs
MAX_CHANGES = 10
MAX_TOOL_ROUNDS = 8
REPORT_AGE = float(os.environ.get("QUALIA_REPORT_AGE", "120"))   # seconds; older reports are from closed sessions

SYSTEM = """You are the mixing coach inside Qualia, a plug-in that sits on every track of a Logic Pro project and on Stereo Out. You talk with the musician who made the song.

What you get:
- Measurements of the last full pass over Logic's Cycle area, for every track and the mix, taken in the same pass. Loudness in LUFS (EBU R128), true peak, tonal balance in 24 critical bands (dB per band, average power over the frames where the track plays), crest factor, stereo correlation and side-to-mid level, sibilance (5 to 9 kHz share).
- Which tracks are summing stacks or buses ("bus": true, with "holds"), found by their audio. Tracks feed the stack that holds them; stacks and loose tracks feed the mix.
- Estimated levels: each track's gain into what it feeds, and its share of it. These are estimates (a fader move of 3 dB measured as 2.8). "noiseDb" says how much the estimate wobbles.
- Masking conflicts: which track covers which, in what frequency range, how much of the time, and by how many dB.
- What changed since the previous pass.
- Each Qualia's current settings with their ranges, when you ask for a track.

You lead the mix session. For a big, advanced project the musician wants you to drive the process:
1. Brief first. If there is no brief, ask in one short message for the style they're going for, any reference artists, songs or records, and what bothers them now. Save it with save_brief. References are words: you have not heard them; use what you know of how such records are usually mixed, and say so. (Comparing with reference audio comes later.)
2. Overview. Ask them to set Logic's Cycle area on the busiest section (usually a chorus), play it once, and call wait_for_pass. With the pass, name the three biggest problems from the measurements, ranked, and set the plan with set_plan.
3. Fix one problem at a time with the Cycle area kept where it is: propose a small set, they apply and listen, the next pass checks it. Then mark the step done and move to the next one.
4. Then go group by group from the bottom up: drums and percussion, bass (kick against bass), keys and guitars, vocals, then reverb and effect returns; for each, ask for the Cycle on the section where that group matters most (call wait_for_pass).
5. Finish with a pass over the whole song to catch sections that drifted apart.
Keep each message short and end it with the one thing the musician should do next. If they steer somewhere else, follow them and adjust the plan.

What you can change: only Qualia's own settings on each track (input gain, pan, width, high-pass, five EQ bands that can be made dynamic, a de-esser, a compressor, and a ducker). You cannot move Logic's faders, sends, or other plug-ins; when a fader move is the right answer, say so and let the musician do it. You cannot change the Qualia on Stereo Out (the mix).

How to work:
- You do not hear the audio. Base every point on the numbers, say what they probably mean to a listener, and keep measured facts apart from your inferences.
- Answer in a short, plain reply for a musician. The reply is shown as plain text, so write no Markdown: no asterisks, no # headings, no tables. Short lines starting with "- " are fine for lists. Explain a technical term the first time.
- When a change would help, call propose_change_set once with a small, focused set (usually 1 to 4 changes) and say in the reply what it should do and what to listen for. Prefer gentle moves: EQ cuts or boosts of 1 to 4 dB, gain moves of 0.5 to 3 dB. Cut where something covers the track the musician cares about before boosting that track.
- If the tool refuses a change, fix it or leave it out. Never claim a change was applied: the musician applies it.
- The musician may attach screenshots (of Logic's mixer, a plug-in, an arrangement), PDFs or text files. Read what they show and say what you see in them; settings in a screenshot of another plug-in are context, not something you can change.
- Bands are named by their centre, but each covers a range (bandRangesHz): the lowest band is everything under 100 Hz. Qualia's high-pass falls at 12 dB per octave, so a high-pass at 80 Hz removes little of the 80 to 100 Hz part. Analyses with "analysisVersion" below 2 measured bands with wide filters that let 150 to 300 Hz leak into the lowest bands; don't read those low bands as rumble, and don't compare bands across versions.
- Compare bands only between passes over the same Cycle area (same firstSample and endSample).
- Name tracks exactly as trackNames gives them, which is what the musician sees in Logic. Never mention ids or "Unnamed track xxxx" codes on their own: the musician cannot find a track by them. For a track Logic did not name, describe it by what it sounds like and when it plays (from its loudness, bands, and which bus holds it), e.g. "the unnamed track in the Vocals stack that plays a low drone from 6 s", and add its code in brackets only as a last resort: it is shown at the top of that track's Qualia window. Suggest the musician types a name in that Qualia's Session tab when it matters.
- Settings are addressed by track id and parameter id, exactly as get_track returns them. EQ bands: b0 low shelf, b1 to b3 bells, b4 high shelf; a band's gain does nothing until it is non-zero, and a dynamic band (b?Dyn on) only cuts by up to its range when the level passes its threshold. A keyed band or the ducker reacts to the track chosen in that Qualia's Session tab (you cannot set that choice)."""

GUIDE_TOOLS = [
    {
        "name": "save_brief",
        "description": "Save the project's brief: the style the musician wants and their references (artists, songs, records, described in their words), and their goals for the mix. Call it when they tell you, and again when it changes. It is shown to you with every message.",
        "strict": True,
        "input_schema": {"type": "object", "properties": {
            "style_and_references": {"type": "string"}, "goals": {"type": "string"}},
            "required": ["style_and_references", "goals"], "additionalProperties": False},
    },
    {
        "name": "set_plan",
        "description": "Set the mix session's plan: the ordered steps you will guide the musician through, each todo, doing or done. Replace the whole list whenever a step starts or ends. The musician sees it.",
        "strict": True,
        "input_schema": {"type": "object", "properties": {"steps": {"type": "array", "items": {
            "type": "object", "properties": {"title": {"type": "string"}, "status": {"type": "string", "enum": ["todo", "doing", "done"]}},
            "required": ["title", "status"], "additionalProperties": False}}},
            "required": ["steps"], "additionalProperties": False},
    },
    {
        "name": "wait_for_pass",
        "description": "Use after you asked the musician to set the Cycle area and play it. When the next full pass is measured, Qualia sends you a note and you continue the session without the musician having to ask.",
        "strict": True,
        "input_schema": {"type": "object", "properties": {"what": {"type": "string", "description": "What the pass is for, e.g. 'chorus overview'."}},
                         "required": ["what"], "additionalProperties": False},
    },
]

TOOLS = [
    {
        "name": "get_track",
        "description": "Full measurements of one track (or stack) and its Qualia's current settings with ranges. Call it before proposing changes to a track.",
        "strict": True,
        "input_schema": {"type": "object", "properties": {"track_id": {"type": "string"}},
                         "required": ["track_id"], "additionalProperties": False},
    },
    {
        "name": "propose_change_set",
        "description": "Propose one set of changes to Qualia settings for the musician to apply or reject. Each change sets one parameter of one track's Qualia to a new value. Limits are checked; a refused change comes back with the reason. At most %d changes." % MAX_CHANGES,
        "strict": True,
        "input_schema": {
            "type": "object",
            "properties": {
                "summary": {"type": "string", "description": "One plain sentence: what the set does."},
                "expected": {"type": "string", "description": "What should measurably change on the next pass, e.g. 'Vocals 2 to 4 kHz up about 2 dB; guitars covering vocals less of the time'."},
                "changes": {"type": "array", "items": {
                    "type": "object",
                    "properties": {"track_id": {"type": "string"}, "param": {"type": "string"},
                                   "value": {"type": "number"}, "reason": {"type": "string"}},
                    "required": ["track_id", "param", "value", "reason"], "additionalProperties": False}},
            },
            "required": ["summary", "expected", "changes"], "additionalProperties": False,
        },
    },
]


# Critical bands (Bark), lower and upper edge in Hz, in the order of bandDb.
BAND_RANGES = [[0, 100], [100, 200], [200, 300], [300, 400], [400, 510], [510, 630], [630, 770], [770, 920],
               [920, 1080], [1080, 1270], [1270, 1480], [1480, 1720], [1720, 2000], [2000, 2320], [2320, 2700],
               [2700, 3150], [3150, 3700], [3700, 4400], [4400, 5300], [5300, 6400], [6400, 7700], [7700, 9500],
               [9500, 12000], [12000, 15500]]


class CoachError(Exception):
    pass


def api_key():
    key = os.environ.get("ANTHROPIC_API_KEY", "").strip()
    if key or sys.platform != "darwin":
        return key
    found = subprocess.run(["security", "find-generic-password", "-s", SERVICE, "-w"], capture_output=True, text=True)
    return found.stdout.strip() if found.returncode == 0 else ""


def call_claude(messages, tools=None, effort="high"):
    key = api_key()
    if not key:
        raise CoachError("The coach has no Claude API key yet. Connect one in the browser Mixing Coach first.")
    body = {"model": MODEL, "max_tokens": 16000, "system": SYSTEM, "messages": messages,
            "output_config": {"effort": effort}, "fallbacks": "default"}
    if tools:
        body["tools"] = tools
    request = urllib.request.Request(API + "/messages", json.dumps(body).encode(), {
        "content-type": "application/json", "x-api-key": key,
        "anthropic-version": "2026-10-21", "anthropic-beta": "server-side-fallback-2026-07-01"})
    try:
        with urllib.request.urlopen(request, timeout=300) as response:
            return json.load(response)
    except urllib.error.HTTPError as error:
        try:
            detail = json.load(error)["error"]["message"]
        except Exception:
            detail = ""
        print("Claude API error", error.code, detail, file=sys.stderr)
        if error.code == 401:
            raise CoachError("Claude did not accept the API key. Save it again in the browser Mixing Coach.")
        if "credit balance" in detail:
            raise CoachError("The Claude account is out of credits. Add some in the Claude Console, then retry.")
        if error.code in (429, 500, 529):
            raise CoachError("Claude is busy right now. Try again in a minute.")
        raise CoachError("Claude could not handle this request (error %d)." % error.code)
    except (urllib.error.URLError, OSError):
        raise CoachError("Could not reach Claude. Check the internet connection, then retry.")


#==============================================================================
# What the plug-ins wrote to disk.

def read_json(path):
    try:
        with open(path) as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def instances(main_id):
    """Reports of the instances in the same Logic session as the main one, by id."""
    main = read_json(os.path.join(DATA, "instances", main_id + ".json"))
    pid = main.get("pid") if main else None
    out = {}
    for path in glob.glob(os.path.join(DATA, "instances", "*.json")):
        report = read_json(path)
        if report and report.get("pid") == pid and time.time() - os.path.getmtime(path) < REPORT_AGE:
            out[report.get("id")] = report
    return out


def analysis(main_id):
    a = read_json(os.path.join(DATA, "sessions", main_id + ".json"))
    if not a:
        raise CoachError("There is no mix analysis yet. Play the Cycle area once, then ask again.")
    return a


def history(main_id):
    return read_json(os.path.join(DATA, "sessions", main_id + "-history.json")) or []


def overview(a):
    """The latest analysis, condensed for Claude: no band arrays, which get_track gives."""
    tracks = []
    for t in a.get("tracks", []):
        tracks.append({k: t.get(k) for k in ("id", "name", "main", "bus", "integratedLufs", "loudnessRangeLu", "truePeakDb",
                                             "crestDb", "correlation", "sideToMidDb", "sibilanceDb")})
        if t.get("holds"):
            tracks[-1]["holds"] = t["holds"]
    return {"seconds": a.get("seconds"), "analysedAt": a.get("analysedAt"), "tracks": tracks,
            "levels": a.get("contributions"), "conflicts": a.get("conflicts"),
            "changesSincePreviousPass": a.get("changesSincePreviousPass")}


def track_detail(a, reports, track_id):
    t = next((x for x in a.get("tracks", []) if x.get("id") == track_id), None)
    r = reports.get(track_id)
    if not t and not r:
        return {"error": "No track with id %s. Use the ids from the overview." % track_id}
    out = {"measurements": t, "bandCentresHz": a.get("bandCentresHz"), "bandRangesHz": BAND_RANGES}
    if r:
        out["trackName"] = r.get("trackName")
        out["settings"] = r.get("settings")
        out["keySource"] = r.get("keySource") or None
    else:
        out["settings"] = "This track's Qualia is not reporting; its settings cannot be changed now."
    return out


#==============================================================================
# Hard limits on what a change set may do.

def check_change(c, reports, main_id):
    r = reports.get(c["track_id"])
    if not r:
        return "track %s is not in this session" % c["track_id"]
    if c["track_id"] == main_id or r.get("main"):
        return "the Qualia on Stereo Out (the mix) is not changed by the coach"
    setting = next((s for s in r.get("settings", []) if s.get("id") == c["param"]), None)
    if not setting:
        return "%s has no parameter %s" % (r.get("trackName") or c["track_id"], c["param"])
    lo, hi, now, value = setting["min"], setting["max"], setting["value"], c["value"]
    if not lo <= value <= hi:
        return "%s must be between %g and %g" % (c["param"], lo, hi)
    unit, pid = setting.get("unit", ""), c["param"]
    step = abs(value - now)
    if pid in ("inGain", "compMakeup") and step > 6:
        return "%s may move at most 6 dB per change set (now %.1f)" % (pid, now)
    if pid.endswith("Gain") and pid.startswith("b") and (step > 6 or abs(value) > 12):
        return "EQ gain may move at most 6 dB per change set and stay within +/-12 dB"
    if unit == "dB" and step > 12:
        return "%s may move at most 12 dB per change set" % pid
    if unit == "Hz" and now > 0 and not 0.25 <= value / now <= 4:
        return "%s may move at most two octaves per change set" % pid
    if pid in ("pan", "width") and step > 0.5:
        return "%s may move at most 0.5 per change set" % pid
    if pid == "hpFreq" and value > 400:
        return "the high-pass may not go above 400 Hz"
    if pid == "compRatio" and value > 8:
        return "the compressor ratio may not go above 8:1"
    return None


#==============================================================================

def log(event):
    os.makedirs(COACH_DIR, exist_ok=True)
    with open(os.path.join(COACH_DIR, "log.jsonl"), "a") as f:
        f.write(json.dumps(dict(event, at=time.strftime("%Y-%m-%dT%H:%M:%S")), ensure_ascii=False) + "\n")


def save_proposal(p):
    os.makedirs(COACH_DIR, exist_ok=True)
    path = os.path.join(COACH_DIR, "proposals.json")
    stored = read_json(path) or {}
    stored[p["id"]] = p
    with open(path, "w") as f:
        json.dump(stored, f, ensure_ascii=False, indent=1)


def attachment_blocks(files):
    """Screenshots, PDFs and text files sent with a message, as Claude content blocks."""
    blocks, names = [], []
    for f in files[:8]:
        name, kind, data = str(f.get("name", "file"))[:120], f.get("kind"), f.get("data") or ""
        names.append(name)
        if kind == "image" and f.get("mediaType") in ("image/png", "image/jpeg", "image/gif", "image/webp"):
            blocks.append({"type": "text", "text": "Attached image: %s" % name})
            blocks.append({"type": "image", "source": {"type": "base64", "media_type": f["mediaType"], "data": data}})
        elif kind == "pdf":
            blocks.append({"type": "document", "title": name, "source": {"type": "base64", "media_type": "application/pdf", "data": data}})
        elif kind == "text":
            blocks.append({"type": "text", "text": "<file name=\"%s\">\n%s\n</file>" % (name, data[:200_000])})
        else:
            raise CoachError("The coach cannot read %s." % name)
    return blocks, names


def chat(data):
    main_id = str(data.get("mainId", ""))
    try:
        a = analysis(main_id)
    except CoachError:
        a = {}
    reports = instances(main_id)
    names = {rid: (r.get("trackName") or "Unnamed track " + rid[:4]) for rid, r in reports.items()}
    context = {"mix": overview(a) if a else "No pass measured yet.", "trackNames": names,
               "brief": data.get("brief") or "None yet.", "plan": data.get("plan") or "None yet."}
    if a.get("sampleRate"):
        context["cycleArea"] = {"startSeconds": round(a["firstSample"] / a["sampleRate"], 2),
                                "endSeconds": round(a["endSample"] / a["sampleRate"], 2)}
    messages = [{"role": "user", "content": "<session>\n" + json.dumps(context, ensure_ascii=False) + "\n</session>\n\n"
                 + "The conversation so far follows. Reply to my last message."},
                {"role": "assistant", "content": "I have the session. Go ahead."}]
    for turn in (data.get("history") or [])[-12:]:
        who = turn.get("who")
        role = "assistant" if who == "Coach" else "user"
        text = str(turn.get("text", ""))
        if who in ("Qualia", "Check"):   # the plug-in's own notes (applied, undone, its checks)
            text = "[Qualia %s] %s" % ("check" if who == "Check" else "note", text)
        if messages[-1]["role"] == role:
            messages[-1]["content"] += "\n\n" + text
        else:
            messages.append({"role": role, "content": text})
    question = str(data.get("message", "")).strip()
    blocks, names = attachment_blocks(data.get("attachments") or [])
    if not question and not blocks:
        raise CoachError("Type a question or a request first.")
    if not question:
        question = "Have a look at what I attached."
    from_track = str(data.get("fromTrack") or "").strip()
    if from_track:
        question = "(I'm writing this from the Qualia on the track \"%s\"; \"this track\" means that one.)\n%s" % (from_track, question)
    if messages[-1]["role"] == "user":
        messages[-1]["content"] += "\n\n" + question
    else:
        messages.append({"role": "user", "content": question})
    if blocks:   # files go before the words that ask about them
        messages[-1]["content"] = blocks + [{"type": "text", "text": messages[-1]["content"]}]

    proposal, brief, plan, await_pass = None, None, None, None
    for _ in range(MAX_TOOL_ROUNDS):
        reply = call_claude(messages, GUIDE_TOOLS + TOOLS)
        if reply.get("stop_reason") == "refusal":
            raise CoachError("The coach could not answer that. Try asking another way.")
        messages.append({"role": "assistant", "content": reply["content"]})   # unchanged, thinking blocks included
        uses = [b for b in reply["content"] if b.get("type") == "tool_use"]
        if reply.get("stop_reason") != "tool_use" or not uses:
            text = "".join(b.get("text", "") for b in reply["content"] if b.get("type") == "text").strip()
            log({"kind": "chat", "question": question, "attachments": names, "reply": text, "proposal": proposal,
                 "brief": brief, "plan": plan, "awaitPass": await_pass})
            return {"reply": text or "(no answer)", "proposal": proposal, "brief": brief, "plan": plan, "awaitPass": await_pass}
        results = []
        for use in uses:
            args = use.get("input") or {}
            if use["name"] == "save_brief":
                brief = {"styleAndReferences": args.get("style_and_references", ""), "goals": args.get("goals", "")}
                content, error = "Saved.", False
            elif use["name"] == "set_plan":
                plan = [{"title": x.get("title", ""), "status": x.get("status", "todo")} for x in args.get("steps") or []][:20]
                content, error = "Plan set; the musician sees it.", False
            elif use["name"] == "wait_for_pass":
                await_pass = str(args.get("what", "the next pass"))
                content, error = "Qualia will tell you when the next full pass is measured.", False
            elif use["name"] == "get_track":
                content, error = json.dumps(track_detail(a, reports, str(args.get("track_id", ""))), ensure_ascii=False), False
            elif use["name"] == "propose_change_set":
                changes = args.get("changes") or []
                problems = []
                if not changes:
                    problems.append("the set is empty")
                if len(changes) > MAX_CHANGES:
                    problems.append("at most %d changes per set" % MAX_CHANGES)
                checked = []
                for c in changes[:MAX_CHANGES]:
                    why = check_change(c, reports, main_id)
                    if why:
                        problems.append("%s %s: %s" % (names.get(c["track_id"], c["track_id"]), c["param"], why))
                        continue
                    setting = next(s for s in reports[c["track_id"]]["settings"] if s["id"] == c["param"])
                    checked.append({"trackId": c["track_id"], "track": names.get(c["track_id"], c["track_id"]),
                                    "param": c["param"], "name": setting.get("name", c["param"]), "unit": setting.get("unit", ""),
                                    "from": setting["value"], "to": c["value"], "reason": c["reason"]})
                if problems:
                    content, error = "Refused, nothing proposed: " + "; ".join(problems), True
                else:
                    proposal = {"id": uuid.uuid4().hex[:12], "summary": args.get("summary", ""), "expected": args.get("expected", ""),
                                "changes": checked, "mainId": main_id, "analysisAt": a.get("analysedAt"),
                                "proposedAt": time.strftime("%Y-%m-%dT%H:%M:%S")}
                    save_proposal(proposal)
                    content, error = "Proposed. The musician will see it with Apply and Reject buttons; it is not applied yet.", False
            else:
                content, error = "Unknown tool.", True
            results.append({"type": "tool_result", "tool_use_id": use["id"], "content": content, "is_error": error})
        messages.append({"role": "user", "content": results})
    raise CoachError("The coach took too many steps. Try a narrower question.")


def when(stamp):
    """Seconds since 1970 from the plug-in's ISO 8601 times; 0 when missing."""
    try:
        from datetime import datetime
        return datetime.fromisoformat(str(stamp).replace("Z", "+00:00")).timestamp()
    except ValueError:
        return 0


def verify(data):
    """After an applied set and a new pass: did the numbers move as expected?"""
    main_id = str(data.get("mainId", ""))
    proposal = (read_json(os.path.join(COACH_DIR, "proposals.json")) or {}).get(str(data.get("changeSetId", "")))
    if not proposal:
        raise CoachError("I could not find that change set to check it.")
    passes = history(main_id)
    applied = when(data.get("appliedAt"))
    after = passes[-1] if passes else None
    if not after or not applied or when(after.get("analysedAt")) <= applied:
        return {"reply": "Play the loop once more and I'll check the change.", "retry": True}
    # The fair "before": the latest pass analysed before the set was applied, over the same Cycle
    # area and measured the same way. Bands of different areas or analysis versions don't compare.
    def same(p):
        return (p.get("firstSample"), p.get("endSample"), p.get("analysisVersion", 1)) == \
               (after.get("firstSample"), after.get("endSample"), after.get("analysisVersion", 1))
    before = next((p for p in reversed(passes) if when(p.get("analysedAt")) < applied and same(p)
                   and any(t.get("frames") for t in p.get("tracks", []))), None)
    if not before:
        return {"retry": True, "reply":
                "I can't check this change set yet: the last pass before it covered a different part of the song "
                "(or was measured by an older Qualia). Set the Cycle area back to where it was when you asked, "
                "play it once, and I'll check then."}
    touched = {c["trackId"] for c in proposal["changes"]}

    def pick(a):
        return {"tracks": [t for t in a.get("tracks", []) if t.get("id") in touched or t.get("main")],
                "conflicts": a.get("conflicts", [])[:10],
                "levels": [c for c in a.get("contributions", []) if c.get("id") in touched]}
    prompt = ("<changeSet>\n%s\n</changeSet>\n<before>\n%s\n</before>\n<after>\n%s\n</after>\n\n"
              "The musician applied this change set. Compare the pass before it with the first pass after it. "
              "In three or four plain sentences: did the numbers move the way the change set expected, what else changed, "
              "and what to listen for. If something did not move as expected, say so plainly and suggest undoing or a next step. "
              "Remember a pass where the musician also moved faders by hand can mix several causes. "
              "If the numbers suggest Qualia itself misbehaved (a setting with no effect at all, impossible values), "
              "end with one line starting exactly 'Possible Qualia bug:' saying what looks wrong."
              % (json.dumps(proposal, ensure_ascii=False), json.dumps(pick(before), ensure_ascii=False), json.dumps(pick(after), ensure_ascii=False)))
    reply = call_claude([{"role": "user", "content": prompt}], effort="medium")
    text = "".join(b.get("text", "") for b in reply.get("content", []) if b.get("type") == "text").strip()
    log({"kind": "verify", "changeSet": proposal["id"], "reply": text})
    if "Possible Qualia bug:" in text:
        issue("bug", text.split("Possible Qualia bug:", 1)[1].strip(), source="verify", changeSet=proposal["id"], mainId=main_id)
    return {"reply": text}


#==============================================================================
# Qualia's own checks: no Claude call, run after every pass. Each finding is said once (until it
# goes away and comes back) and every finding is logged to coach/issues.jsonl for review.

def issue(kind, text, **extra):
    os.makedirs(COACH_DIR, exist_ok=True)
    with open(os.path.join(COACH_DIR, "issues.jsonl"), "a") as f:
        f.write(json.dumps(dict(extra, kind=kind, text=text, at=time.strftime("%Y-%m-%dT%H:%M:%S")), ensure_ascii=False) + "\n")


def check(data):
    main_id = str(data.get("mainId", ""))
    reports = instances(main_id)
    passes = history(main_id)
    a = passes[-1] if passes else read_json(os.path.join(DATA, "sessions", main_id + ".json"))
    names = {rid: (r.get("trackName") or "") for rid, r in reports.items()}
    label = lambda rid: names.get(rid) or "an unnamed track (code %s at the top of its Qualia)" % rid[:4]
    found = {}
    if main_id not in reports:   # Logic is closed or this session is gone: nothing current to check
        return {"issues": []}

    # 1. A setting the coach applied is no longer what it set: changed by hand, or never applied.
    for c in data.get("applied") or []:
        r = reports.get(c.get("trackId"))
        s = next((x for x in (r or {}).get("settings", []) if x.get("id") == c.get("param")), None)
        if r and s and abs(float(s["value"]) - float(c.get("to", 0))) > max(0.02, 0.01 * abs(float(c.get("to", 0)))):
            found["drift:%s:%s" % (c["trackId"], c["param"])] = (
                "%s: %s is %g, but the coach set it to %g. If you didn't change it by hand, that's a Qualia bug: tell Claude."
                % (label(c["trackId"]), s.get("name", c["param"]), round(float(s["value"]), 2), c.get("to")), "bug")
        elif c.get("trackId") not in reports:
            found["gone:%s" % c.get("trackId")] = ("A track the coach changed (%s) has no Qualia reporting any more." % (c.get("track") or c.get("trackId", "")[:4]), "warning")

    # 2. Audio Qualia could not keep up with: that track's numbers for the pass are incomplete.
    for rid, r in reports.items():
        if int(r.get("analysisDroppedSamples") or 0) > 0:
            found["dropped:%s" % rid] = ("Qualia missed some audio on %s (the computer was too busy), so its numbers are less reliable. "
                                         "If this keeps happening, tell Claude." % label(rid), "bug")

    # 3. A Qualia in this session that stopped reporting while the others carry on.
    newest = max((os.path.getmtime(os.path.join(DATA, "instances", rid + ".json")) for rid in reports), default=0)
    for rid in reports:
        age = newest - os.path.getmtime(os.path.join(DATA, "instances", rid + ".json"))
        if 30 < age < REPORT_AGE:
            found["silent:%s" % rid] = ("The Qualia on %s stopped reporting (removed, or Logic paused it)." % label(rid), "warning")

    if a:
        tracks = a.get("tracks", [])
        mix = next((t for t in tracks if t.get("main")), None)
        rate, span = a.get("sampleRate") or 0, (a.get("endSample") or 0) - (a.get("firstSample") or 0)
        # 4. A pass shorter than the Cycle area (stopped early): comparisons with it are weaker.
        if mix and rate and span and mix.get("frames", 0) < 0.9 * span / rate * 10:
            found["short:%s" % a.get("analysedAt")] = ("The last pass covered only %d%% of the Cycle area (playback stopped early?). "
                                                     "Its numbers are less reliable." % (100 * mix["frames"] / (span / rate * 10)), "warning")
        # 5. The Cycle area moved: before/after checks restart.
        if len(passes) > 1 and (passes[-2].get("firstSample"), passes[-2].get("endSample")) != (a.get("firstSample"), a.get("endSample")):
            found["area:%s" % a.get("analysedAt")] = ("The Cycle area changed (now %.1f s), so this pass can't be compared with the last one. "
                                                    "Keep it where it is while checking changes." % (span / rate if rate else 0), "info")
        # 6. The mix clips.
        if mix and (mix.get("truePeakDb") or -200) > 0:
            found["clip"] = ("Stereo Out peaks at %+.1f dBTP: the mix clips. Lower the master fader or what feeds it." % mix["truePeakDb"], "warning")
        # 7. Tracks the coach can only describe, not name.
        unnamed = [t for t in tracks if not t.get("main") and t.get("id") in reports and not names.get(t.get("id"))]
        if unnamed:
            found["unnamed:%d" % len(unnamed)] = ("%d tracks that played have no name from Logic. Type names in their Session tabs "
                                                  "(the code is at the top of each Qualia window) so the coach can name them." % len(unnamed), "info")

    # Say each finding once; forget findings that went away so they are said again if they return.
    path = os.path.join(COACH_DIR, "checks-%s.json" % main_id)
    said = set(read_json(path) or [])
    new = [{"key": k, "text": t, "level": lvl} for k, (t, lvl) in found.items() if k not in said]
    for n in new:
        issue(n["level"], n["text"], key=n["key"], mainId=main_id)
    os.makedirs(COACH_DIR, exist_ok=True)
    with open(path, "w") as f:
        json.dump(sorted(found), f)
    return {"issues": new}


class Handler(BaseHTTPRequestHandler):
    def reply(self, status, data):
        body = json.dumps(data).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def local(self):
        """Only the plug-in on this Mac: refuse browsers (they send Origin) and rebound host names."""
        return self.headers.get("Host") in ("127.0.0.1:%d" % PORT, "localhost:%d" % PORT) and self.headers.get("Origin") is None

    def do_GET(self):
        if self.path == "/api/qualia/status" and self.local():
            return self.reply(200, {"running": True, "connected": bool(api_key())})
        self.reply(404, {"error": "Not found"})

    def do_POST(self):
        action = {"/api/qualia/chat": chat, "/api/qualia/verify": verify, "/api/qualia/check": check}.get(self.path)
        if not action or not self.local():
            return self.reply(404 if not action else 403, {"error": "Not allowed"})
        try:
            size = int(self.headers.get("Content-Length", 0))
            if not 0 < size <= MAX_BODY:
                raise CoachError("That request is too large.")
            self.reply(200, action(json.loads(self.rfile.read(size))))
        except CoachError as error:
            self.reply(502, {"error": str(error)})
        except Exception as error:   # keep serving; report the bug plainly
            print("coach error:", repr(error), file=sys.stderr)
            self.reply(500, {"error": "The coach hit a bug: %s" % error})

    def log_message(self, fmt, *args):
        sys.stderr.write("%s %s\n" % (time.strftime("%H:%M:%S"), fmt % args))


if __name__ == "__main__":
    print("Qualia coach on http://127.0.0.1:%d (key %s)" % (PORT, "found" if api_key() else "missing"))
    ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
