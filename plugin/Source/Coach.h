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
        apply.onClick = [this] { actions.apply(); refresh(); };
        reject.onClick = [this] { actions.reject(); refresh(); };
        undo.onClick = [this] { actions.undo(); refresh(); };
        for (auto* c : std::initializer_list<juce::Component*> { &log, &input, &send, &apply, &reject, &undo, &status })
            addAndMakeVisible (c);
        startTimerHz (4);
        refresh();
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (12);
        auto bottom = r.removeFromBottom (32);
        send.setBounds (bottom.removeFromRight (80));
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

    void refresh()
    {
        juce::String text;
        if (! actions.isMain())
            text << "The coach lives in the Qualia on Stereo Out. Open that one to talk to it.\n";
        for (const auto& l : state.lines)
            text << l.who << ": " << l.text << "\n\n";
        if (text != shown)
        {
            shown = text;
            log.setText (text, false);
            log.moveCaretToEnd();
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
        status.setText (state.busy ? "The coach is thinking..." : pending ? "A change set is waiting for you." : "",
                        juce::dontSendNotification);
    }

    CoachState& state;
    Actions actions;
    juce::String shown;
    juce::TextEditor log, input;
    juce::TextButton send { "Send" }, apply { "Apply changes" }, reject { "Reject" }, undo { "Undo last set" };
    juce::Label status;
};

} // namespace qualia
