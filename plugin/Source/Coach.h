// Phase 5: the coach. The Qualia on Stereo Out talks to the local agent service
// (plugin/agent/agent_server.py on 127.0.0.1:8001), which reads the session analysis and every
// instance's settings from disk, asks Claude, and returns a reply and possibly a proposed change
// set. Nothing is applied until the musician presses Apply; every applied set can be undone.
#pragma once

#include <juce_core/juce_core.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace qualia
{

bool startSystemDictation();   // Dictation.mm

constexpr const char* coachUrl = "http://127.0.0.1:8001";

// One change in a change set, with what is needed to undo it.
struct CoachChange
{
    juce::String trackId, track, param, name, unit, reason;
    float from = 0, to = 0, previous = 0;
    bool applied = false;
};

struct ChangeSet
{
    juce::String id, summary, expected;
    std::vector<CoachChange> changes;
    enum class State { proposed, applied, undone, rejected } state = State::proposed;
    juce::String appliedAt;
    bool verified = false;
};

// Message-thread state plus one background request at a time.
class CoachState
{
public:
    struct Line { juce::String who, text; };

    std::vector<Line> lines;
    std::vector<ChangeSet> sets;   // newest last
    std::atomic<bool> busy { false };

    // Sends the musician's message (or a verify request) on a background thread. done runs on
    // the message thread with the parsed reply or an error text.
    void post (const juce::String& path, const juce::var& body, std::function<void (const juce::var&, const juce::String&)> done)
    {
        if (busy.exchange (true)) return;
        const auto json = juce::JSON::toString (body, true);
        pool.addJob ([this, path, json, done]
        {
            juce::var reply; juce::String error;
            ensureService();
            const auto url = juce::URL (juce::String (coachUrl) + path).withPOSTData (json);
            int status = 0;
            auto stream = url.createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inPostData)
                                                     .withExtraHeaders ("Content-Type: application/json")
                                                     .withConnectionTimeoutMs (300000)
                                                     .withStatusCode (&status));
            if (stream == nullptr)
                error = "The coach is not running. Start it with plugin/agent/start-coach.command.";
            else
            {
                reply = juce::JSON::parse (stream->readEntireStreamAsString());
                if (status != 200 || ! reply.isObject())
                    error = reply.getProperty ("error", "The coach could not answer (status " + juce::String (status) + ").").toString();
            }
            juce::MessageManager::callAsync ([this, reply, error, done] { busy = false; done (reply, error); });
        });
    }

    ~CoachState() { pool.removeAllJobs (true, 2000); }

    // Background thread: starts the coach service if it is not answering. build.sh installs it in
    // Application Support; it keeps running after Logic quits, detached from this process.
    static void ensureService()
    {
        auto running = []
        {
            auto s = juce::URL (juce::String (coachUrl) + "/api/qualia/status")
                         .createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress).withConnectionTimeoutMs (1500));
            return s != nullptr && s->readEntireStreamAsString().contains ("running");
        };
        if (running()) return;
        const auto folder = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                                .getChildFile ("Application Support/Qualia/coach-service");
        const auto script = folder.getChildFile ("agent_server.py");
        if (! script.existsAsFile()) return;
        const auto log = folder.getChildFile ("service.log");
        juce::ChildProcess launcher;
        launcher.start (juce::StringArray { "/bin/sh", "-c",
            "nohup /usr/bin/python3 " + script.getFullPathName().quoted ('\'') + " >> " + log.getFullPathName().quoted ('\'') + " 2>&1 &" });
        launcher.waitForProcessToFinish (3000);
        for (int i = 0; i < 20 && ! running(); ++i) juce::Thread::sleep (250);
    }

    // Saved with the project: the conversation and every change set, so Undo works after reopening.
    juce::var toVar() const
    {
        auto* o = new juce::DynamicObject();
        juce::Array<juce::var> ls, ss;
        for (size_t i = lines.size() > 60 ? lines.size() - 60 : 0; i < lines.size(); ++i)
        {
            auto* l = new juce::DynamicObject();
            l->setProperty ("who", lines[i].who); l->setProperty ("text", lines[i].text);
            ls.add (juce::var (l));
        }
        for (const auto& s : sets)
        {
            auto* x = new juce::DynamicObject();
            x->setProperty ("id", s.id); x->setProperty ("summary", s.summary); x->setProperty ("expected", s.expected);
            x->setProperty ("state", (int) s.state); x->setProperty ("appliedAt", s.appliedAt); x->setProperty ("verified", s.verified);
            juce::Array<juce::var> cs;
            for (const auto& c : s.changes)
            {
                auto* y = new juce::DynamicObject();
                y->setProperty ("trackId", c.trackId); y->setProperty ("track", c.track); y->setProperty ("param", c.param);
                y->setProperty ("name", c.name); y->setProperty ("unit", c.unit); y->setProperty ("reason", c.reason);
                y->setProperty ("from", c.from); y->setProperty ("to", c.to); y->setProperty ("previous", c.previous);
                y->setProperty ("applied", c.applied);
                cs.add (juce::var (y));
            }
            x->setProperty ("changes", cs);
            ss.add (juce::var (x));
        }
        o->setProperty ("lines", ls);
        o->setProperty ("sets", ss);
        return juce::var (o);
    }

    void fromVar (const juce::var& v)
    {
        lines.clear(); sets.clear();
        if (auto* ls = v.getProperty ("lines", {}).getArray())
            for (const auto& l : *ls) lines.push_back ({ l.getProperty ("who", {}).toString(), l.getProperty ("text", {}).toString() });
        if (auto* ss = v.getProperty ("sets", {}).getArray())
            for (const auto& x : *ss)
            {
                auto s = parseProposal (x);
                s.state = (ChangeSet::State) juce::jlimit (0, 3, (int) x.getProperty ("state", 0));
                if (s.state == ChangeSet::State::proposed) s.state = ChangeSet::State::rejected;   // a stale proposal is not offered again
                s.appliedAt = x.getProperty ("appliedAt", {}).toString();
                s.verified = true;
                if (auto* cs = x.getProperty ("changes", {}).getArray())
                    for (size_t i = 0; i < s.changes.size() && (int) i < cs->size(); ++i)
                    {
                        s.changes[i].previous = (float) (double) (*cs)[(int) i].getProperty ("previous", 0.0);
                        s.changes[i].applied = (bool) (*cs)[(int) i].getProperty ("applied", false);
                    }
                sets.push_back (std::move (s));
            }
    }

    static ChangeSet parseProposal (const juce::var& p)
    {
        ChangeSet s;
        s.id = p.getProperty ("id", {}).toString();
        s.summary = p.getProperty ("summary", {}).toString();
        s.expected = p.getProperty ("expected", {}).toString();
        if (auto* arr = p.getProperty ("changes", {}).getArray())
            for (const auto& c : *arr)
            {
                CoachChange x;
                x.trackId = c.getProperty ("trackId", {}).toString();
                x.track = c.getProperty ("track", {}).toString();
                x.param = c.getProperty ("param", {}).toString();
                x.name = c.getProperty ("name", {}).toString();
                x.unit = c.getProperty ("unit", {}).toString();
                x.reason = c.getProperty ("reason", {}).toString();
                x.from = (float) (double) c.getProperty ("from", 0.0);
                x.to = (float) (double) c.getProperty ("to", 0.0);
                s.changes.push_back (x);
            }
        return s;
    }

private:
    juce::ThreadPool pool { juce::ThreadPoolOptions{}.withNumberOfThreads (1).withThreadName ("Qualia coach") };
};

// The Coach tab: conversation, the proposed change set, Apply / Reject / Undo.
class CoachView final : public juce::Component, private juce::Timer
{
public:
    struct Actions
    {
        std::function<void (const juce::String&)> send;
        std::function<void()> apply, reject, undo;
        std::function<bool()> isMain;
    };

    CoachView (CoachState& s, Actions a) : state (s), actions (std::move (a))
    {
        log.setMultiLine (true);
        log.setReadOnly (true);
        log.setScrollbarsShown (true);
        log.setCaretVisible (false);
        log.setColour (juce::TextEditor::backgroundColourId, juce::Colour (0xff120f18));
        log.setFont (juce::FontOptions (14.0f));
        input.setTextToShowWhenEmpty ("Ask the coach, e.g. \"the vocal gets lost in the chorus\"", juce::Colours::grey);
        input.onReturnKey = [this] { sendInput(); };
        send.onClick = [this] { sendInput(); };
        dictate.setTooltip ("Speak instead of typing (Mac dictation). Click Send when the text looks right.");
        dictate.onClick = [this]
        {
            input.grabKeyboardFocus();
            input.moveCaretToEnd();
            juce::Timer::callAfterDelay (150, [this]
            {
                if (! startSystemDictation())
                    dictationHint = "Dictation is not available here. Turn it on in System Settings > Keyboard > Dictation, "
                                    "then click in the prompt line and press the dictation key (or Fn twice).";
            });
        };
        apply.onClick = [this] { actions.apply(); refresh(); };
        reject.onClick = [this] { actions.reject(); refresh(); };
        undo.onClick = [this] { actions.undo(); refresh(); };
        for (auto* c : std::initializer_list<juce::Component*> { &log, &input, &send, &dictate, &apply, &reject, &undo, &status })
            addAndMakeVisible (c);
        startTimerHz (4);
        refresh();
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (12);
        auto bottom = r.removeFromBottom (32);
        send.setBounds (bottom.removeFromRight (70));
        bottom.removeFromRight (6);
        dictate.setBounds (bottom.removeFromRight (80));
        bottom.removeFromRight (6);
        input.setBounds (bottom);
        r.removeFromBottom (8);
        auto buttons = r.removeFromBottom (30);
        apply.setBounds (buttons.removeFromLeft (110));
        buttons.removeFromLeft (6);
        reject.setBounds (buttons.removeFromLeft (90));
        buttons.removeFromLeft (6);
        undo.setBounds (buttons.removeFromLeft (110));
        buttons.removeFromLeft (10);
        status.setBounds (buttons);
        r.removeFromBottom (8);
        log.setBounds (r);
    }

    void paint (juce::Graphics& g) override { g.fillAll (juce::Colour (0xff17131f)); }

private:
    void sendInput()
    {
        const auto text = input.getText().trim();
        if (text.isEmpty() || state.busy) return;
        input.clear();
        actions.send (text);
        refresh();
    }

    void timerCallback() override { refresh(); }

    // Your messages: bold, in Qualia's violet, on their own line under "You". The coach's: light
    // grey. Messages from Qualia itself (applied, undone): smaller and dimmer.
    void rebuildLog()
    {
        log.setReadOnly (false);
        log.clear();
        auto add = [this] (const juce::String& t, juce::Colour c, float size, bool bold)
        {
            log.setFont (juce::FontOptions (size, bold ? juce::Font::bold : juce::Font::plain));
            log.setColour (juce::TextEditor::textColourId, c);
            log.insertTextAtCaret (t);
        };
        if (! actions.isMain())
            add ("The coach lives in the Qualia on Stereo Out. Open that one to talk to it.\n", juce::Colours::grey, 14.0f, false);
        for (const auto& l : state.lines)
        {
            if (l.who == "You")
            {
                add ("You\n", juce::Colour (0xffb58cff), 12.0f, true);
                add (l.text + "\n\n", juce::Colour (0xffd9c6ff), 15.0f, true);
            }
            else if (l.who == "Coach")
            {
                add ("Coach\n", juce::Colour (0xff7fd1b9), 12.0f, true);
                add (l.text + "\n\n", juce::Colour (0xffe6e6e6), 14.0f, false);
            }
            else
                add (l.text + "\n\n", juce::Colour (0xff9a93a8), 13.0f, false);
        }
        log.setReadOnly (true);
        log.moveCaretToEnd();
    }

    void refresh()
    {
        juce::String text;   // only to notice a change
        for (const auto& l : state.lines) text << l.who << l.text;
        text << (actions.isMain() ? "m" : "t");
        if (text != shown)
        {
            shown = text;
            rebuildLog();
        }
        const ChangeSet* pending = nullptr;
        const ChangeSet* lastApplied = nullptr;
        for (const auto& s : state.sets)
        {
            if (s.state == ChangeSet::State::proposed) pending = &s;
            if (s.state == ChangeSet::State::applied) lastApplied = &s;
        }
        apply.setEnabled (pending != nullptr);
        reject.setEnabled (pending != nullptr);
        undo.setEnabled (lastApplied != nullptr);
        send.setEnabled (! state.busy);
        status.setText (state.busy ? "The coach is thinking..." : pending ? "A change set is waiting for you." : dictationHint,
                        juce::dontSendNotification);
    }

    CoachState& state;
    Actions actions;
    juce::String shown;
    juce::TextEditor log, input;
    juce::String dictationHint;
    juce::TextButton dictate { "Dictate" };
    juce::TextButton send { "Send" }, apply { "Apply changes" }, reject { "Reject" }, undo { "Undo last set" };
    juce::Label status;
};

} // namespace qualia
