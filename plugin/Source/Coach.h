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

bool startSystemDictation();                                   // Dictation.mm
bool clipboardImagePng (std::vector<unsigned char>& out);      // Dictation.mm
bool systemSymbolPng (const char* name, int pixels, std::vector<unsigned char>& out);   // Dictation.mm

// A round icon button with a macOS symbol, tinted; falls back to a short text label.
class IconButton final : public juce::Button
{
public:
    IconButton (const char* symbol, juce::String fallbackText, juce::String tip, bool filled = false)
        : juce::Button (tip), fallback (std::move (fallbackText)), solid (filled)
    {
        std::vector<unsigned char> png;
        if (systemSymbolPng (symbol, 64, png)) icon = juce::ImageFileFormat::loadFrom (png.data(), png.size());
        setTooltip (tip);
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
    }

    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        auto r = getLocalBounds().toFloat().reduced (1.0f);
        const auto violet = juce::Colour (0xff9900ff);
        if (solid)
        {
            g.setColour (isEnabled() ? (down ? violet.darker (0.3f) : over ? violet.brighter (0.15f) : violet) : juce::Colour (0xff3a3344));
            g.fillEllipse (r);
        }
        else if (over || down)
        {
            g.setColour (juce::Colours::white.withAlpha (down ? 0.16f : 0.08f));
            g.fillEllipse (r);
        }
        const auto ink = solid ? juce::Colours::white : isEnabled() ? juce::Colour (0xffc9c2d6) : juce::Colours::grey;
        g.setColour (active ? violet.brighter (0.4f) : ink);
        if (icon.isValid())
            g.drawImage (icon, r.reduced (r.getWidth() * 0.26f), juce::RectanglePlacement::centred, true);
        else
        {
            g.setFont (juce::FontOptions (13.0f, juce::Font::bold));
            g.drawText (fallback, r, juce::Justification::centred);
        }
    }

    bool active = false;

private:
    juce::Image icon;
    juce::String fallback;
    bool solid;
};

// A file or screenshot sent with the next message. Images are scaled to at most 1568 px on the
// long side (what Claude reads at full detail) and sent as PNG; PDFs and text files as they are.
struct Attachment
{
    juce::String name, kind, mediaType, data;   // kind: image, pdf, text; data: base64, or the text

    static constexpr int maxSide = 1568;

    static juce::String fromImage (const juce::Image& source, const juce::String& name, Attachment& out)
    {
        if (! source.isValid()) return "Could not read " + name + " as an image.";
        auto image = source;
        const auto longSide = juce::jmax (image.getWidth(), image.getHeight());
        if (longSide > maxSide)
        {
            const auto scale = (double) maxSide / longSide;
            image = image.rescaled (juce::jmax (1, juce::roundToInt (image.getWidth() * scale)),
                                    juce::jmax (1, juce::roundToInt (image.getHeight() * scale)),
                                    juce::Graphics::highResamplingQuality);
        }
        juce::MemoryOutputStream png;
        juce::PNGImageFormat().writeImageToStream (image, png);
        out = { name, "image", "image/png", juce::Base64::toBase64 (png.getData(), png.getDataSize()) };
        return {};
    }

    static juce::String fromFile (const juce::File& f, Attachment& out)
    {
        const auto ext = f.getFileExtension().toLowerCase();
        if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".gif" || ext == ".webp" || ext == ".heic" || ext == ".tif" || ext == ".tiff" || ext == ".bmp")
            return fromImage (juce::ImageFileFormat::loadFrom (f), f.getFileName(), out);
        if (f.getSize() > 20 * 1024 * 1024) return f.getFileName() + " is larger than 20 MB.";
        if (ext == ".pdf")
        {
            juce::MemoryBlock bytes;
            if (! f.loadFileAsData (bytes)) return "Could not read " + f.getFileName() + ".";
            out = { f.getFileName(), "pdf", "application/pdf", juce::Base64::toBase64 (bytes.getData(), bytes.getSize()) };
            return {};
        }
        if (ext == ".txt" || ext == ".md" || ext == ".csv" || ext == ".json" || ext == ".rtf" || ext == ".lrc")
        {
            if (f.getSize() > 500 * 1024) return f.getFileName() + " is too long for a text attachment.";
            out = { f.getFileName(), "text", "text/plain", f.loadFileAsString() };
            return {};
        }
        return f.getFileName() + ": the coach can read images (screenshots), PDFs and text files.";
    }
};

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
    bool verified = false, retryNoted = false;
};

// Message-thread state plus one background request at a time.
class CoachState
{
public:
    struct Line { juce::String who, text, from; };   // from: the track whose Qualia it was typed in

    std::vector<Line> lines;
    std::vector<Attachment> pending;   // sent with the next message, then cleared
    juce::var brief, plan;             // the session's brief and plan, as the coach set them
    juce::String awaitPass;            // the coach waits for the next pass (what it is for)
    bool passReady = false;            // a pass arrived while it waited: continue when free
    std::vector<ChangeSet> sets;   // newest last
    std::atomic<bool> busy { false };

    // Sends the musician's message (or a verify request) on a background thread. done runs on
    // the message thread with the parsed reply or an error text.
    // background: Qualia's own checks; they queue behind a conversation request instead of being
    // refused, and don't show "thinking".
    void post (const juce::String& path, const juce::var& body, std::function<void (const juce::var&, const juce::String&)> done,
               bool background = false)
    {
        if (! background && busy.exchange (true)) return;
        const auto json = juce::JSON::toString (body, true);
        auto stillAlive = alive;
        pool.addJob ([this, path, json, done, background, stillAlive]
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
            juce::MessageManager::callAsync ([this, reply, error, done, background, stillAlive]
            {
                if (! *stillAlive) return;   // the plug-in was closed while the request ran
                if (! background) busy = false;
                done (reply, error);
            });
        });
    }

    ~CoachState() { *alive = false; pool.removeAllJobs (true, 2000); }
    std::shared_ptr<bool> alive = std::make_shared<bool> (true);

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
            if (lines[i].from.isNotEmpty()) l->setProperty ("from", lines[i].from);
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
        o->setProperty ("brief", brief);
        o->setProperty ("plan", plan);
        return juce::var (o);
    }

    void fromVar (const juce::var& v)
    {
        lines.clear(); sets.clear();
        brief = v.getProperty ("brief", {});
        plan = v.getProperty ("plan", {});
        if (auto* ls = v.getProperty ("lines", {}).getArray())
            for (const auto& l : *ls) lines.push_back ({ l.getProperty ("who", {}).toString(), l.getProperty ("text", {}).toString(),
                                                         l.getProperty ("from", {}).toString() });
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
        std::function<CoachState*()> state;                  // the project's conversation (on Stereo Out); null if none
        std::function<void (const juce::String&)> send;   // takes st().pending with it
        std::function<void()> apply, reject, undo;
        std::function<bool()> isMain;
        std::function<void()> start;                         // begins a guided session (empty conversation)
        std::function<void()> briefChanged;                  // the musician edited the style field: save
    };

    explicit CoachView (Actions a) : actions (std::move (a))
    {
        log.setMultiLine (true);
        log.setReadOnly (true);
        log.setScrollbarsShown (true);
        log.setCaretVisible (false);
        log.setColour (juce::TextEditor::backgroundColourId, juce::Colour (0xff120f18));
        log.setFont (juce::FontOptions (14.0f));
        input.setTextToShowWhenEmpty ("Ask the coach...", juce::Colours::grey);
        input.onReturnKey = [this] { sendInput(); };
        input.setColour (juce::TextEditor::backgroundColourId, juce::Colours::transparentBlack);
        input.setColour (juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
        input.setColour (juce::TextEditor::focusedOutlineColourId, juce::Colours::transparentBlack);
        input.setFont (juce::FontOptions (15.0f));
        input.setIndents (4, 7);
        input.onFocusLost = [this] { repaint(); };
        send.onClick = [this] { sendInput(); };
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
        attach.onClick = [this]
        {
            chooser = std::make_unique<juce::FileChooser> ("Attach files for the coach",
                juce::File::getSpecialLocation (juce::File::userDesktopDirectory),
                "*.png;*.jpg;*.jpeg;*.gif;*.webp;*.heic;*.tif;*.tiff;*.bmp;*.pdf;*.txt;*.md;*.csv;*.json;*.rtf");
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                                      | juce::FileBrowserComponent::canSelectMultipleItems,
                                  [this] (const juce::FileChooser& fc)
                                  {
                                      for (const auto& f : fc.getResults()) addAttachment (f);
                                      refresh();
                                  });
        };
        paste.onClick = [this]
        {
            std::vector<unsigned char> png;
            if (! clipboardImagePng (png))
                note = "There is no image on the clipboard. Take a screenshot with Cmd-Ctrl-Shift-4, then press Paste.";
            else
            {
                Attachment a;
                auto error = Attachment::fromImage (juce::ImageFileFormat::loadFrom (png.data(), png.size()),
                                                    "Screenshot " + juce::Time::getCurrentTime().formatted ("%H.%M.%S"), a);
                if (error.isNotEmpty()) note = error; else add (std::move (a));
            }
            refresh();
        };
        clearFiles.setTooltip ("Remove the attachments from your next message.");
        clearFiles.onClick = [this] { st().pending.clear(); note.clear(); refresh(); };
        apply.onClick = [this] { actions.apply(); refresh(); };
        reject.onClick = [this] { actions.reject(); refresh(); };
        undo.onClick = [this] { actions.undo(); refresh(); };
        input.setMultiLine (true, true);
        input.setReturnKeyStartsNewLine (false);   // Return sends; long text wraps and the field grows
        input.setScrollbarsShown (true);
        input.onTextChange = [this] { resized(); repaint(); };
        styleLabel.setText ("Style & references", juce::dontSendNotification);
        styleLabel.setColour (juce::Label::textColourId, juce::Colour (0xffb58cff));
        styleLabel.setFont (juce::FontOptions (13.0f, juce::Font::bold));
        styleEdit.setTextToShowWhenEmpty ("e.g. warm, organic, big chorus; Bon Iver \"22, A Million\"", juce::Colours::grey);
        styleEdit.setColour (juce::TextEditor::backgroundColourId, juce::Colour (0xff221c2c));
        styleEdit.setColour (juce::TextEditor::outlineColourId, juce::Colour (0xff4a4256));
        styleEdit.setFont (juce::FontOptions (14.0f));
        styleEdit.setIndents (6, 6);
        auto storeStyle = [this]
        {
            auto& state = st();
            auto* o = new juce::DynamicObject();
            if (auto* old = state.brief.getDynamicObject())
                for (const auto& p : old->getProperties()) o->setProperty (p.name, p.value);
            o->setProperty ("styleAndReferences", styleEdit.getText().trim());
            state.brief = juce::var (o);
            if (actions.briefChanged) actions.briefChanged();
        };
        styleEdit.onReturnKey = [this, storeStyle] { storeStyle(); input.grabKeyboardFocus(); };
        styleEdit.onFocusLost = storeStyle;
        for (auto* c : std::initializer_list<juce::Component*> { &log, &input, &send, &dictate, &attach, &paste, &clearFiles, &files, &apply, &reject, &undo, &status, &styleLabel, &styleEdit })
            addAndMakeVisible (c);
        startTimerHz (4);
        refresh();
    }

    void resized() override
    {
        // The prompt line works like Claude's: one rounded field with + and the screenshot icon on
        // the left, the mic and a round send button on the right. Attachments show above it.
        auto r = getLocalBounds().reduced (12);
        // Style & references sit at the top; the prompt field grows with what you type (up to 8 lines).
        auto styleRow = r.removeFromTop (30);
        styleLabel.setBounds (styleRow.removeFromLeft (130));
        styleEdit.setBounds (styleRow);
        r.removeFromTop (8);
        // One line keeps the 44 px bar; each further line (about 19 px) grows it, up to 8 lines.
        const int textH = input.isEmpty() ? 0 : juce::jlimit (0, 8 * 19, (int) std::ceil (input.getTextHeight()) - 7);
        pill = r.removeFromBottom (juce::jmax (44, textH + 25));
        auto inside = pill.reduced (6, 6);
        auto iconRow = [&] (juce::Rectangle<int> column) { return column.removeFromBottom (32); };
        attach.setBounds (iconRow (inside.removeFromLeft (32)));
        inside.removeFromLeft (2);
        paste.setBounds (iconRow (inside.removeFromLeft (32)));
        inside.removeFromLeft (6);
        send.setBounds (iconRow (inside.removeFromRight (32)));
        inside.removeFromRight (4);
        dictate.setBounds (iconRow (inside.removeFromRight (32)));
        inside.removeFromRight (6);
        input.setBounds (inside);
        const bool showFiles = ! st().pending.empty() || note.isNotEmpty();
        files.setVisible (showFiles);
        clearFiles.setVisible (! st().pending.empty());
        if (showFiles)
        {
            r.removeFromBottom (4);
            auto fileRow = r.removeFromBottom (24);
            clearFiles.setBounds (fileRow.removeFromRight (st().pending.empty() ? 0 : 60));
            files.setBounds (fileRow);
        }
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

    void setDraft (const juce::String& t) { input.setText (t, true); }   // for render checks

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff17131f));
        const auto p = pill.toFloat().reduced (0.5f);
        g.setColour (juce::Colour (0xff221c2c));
        g.fillRoundedRectangle (p, 14.0f);
        g.setColour (input.hasKeyboardFocus (false) ? juce::Colour (0xff9900ff).withAlpha (0.7f) : juce::Colour (0xff4a4256));
        g.drawRoundedRectangle (p, 14.0f, 1.0f);
    }

private:
    void sendInput()
    {
        const auto text = input.getText().trim();
        if ((text.isEmpty() && st().pending.empty()) || st().busy) return;
        note.clear();
        input.clear();
        actions.send (text);
        refresh();
    }

    void addAttachment (const juce::File& f)
    {
        Attachment a;
        auto error = Attachment::fromFile (f, a);
        if (error.isNotEmpty()) note = error; else add (std::move (a));
    }

    void add (Attachment a)
    {
        if (st().pending.size() >= 8) { note = "At most 8 attachments per message."; return; }
        st().pending.push_back (std::move (a));
        note.clear();
    }

    void timerCallback() override { refresh(); }

    // Opening the Coach tab on a project with no conversation lets the coach start the session.
    void visibilityChanged() override
    {
        if (isShowing() && ! startedHere && actions.start && actions.state && actions.state() != nullptr
            && st().lines.empty() && ! st().busy)
        {
            startedHere = true;
            actions.start();
        }
    }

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
        if (actions.state == nullptr || actions.state() == nullptr)
            add ("The coach needs a Qualia on Stereo Out. Add one there, then you can talk to the coach from any track.\n",
                 juce::Colours::grey, 14.0f, false);
        for (const auto& l : st().lines)
        {
            if (l.who == "You")
            {
                add (l.from.isEmpty() ? juce::String ("You\n") : "You  (on " + l.from + ")\n", juce::Colour (0xff5aa9ff), 12.0f, true);
                add (l.text + "\n\n", juce::Colour (0xffcfe4ff), 15.0f, true);
            }
            else if (l.who == "Coach")
            {
                add ("Coach\n", juce::Colour (0xff4fd18b), 12.0f, true);
                add (l.text + "\n\n", juce::Colour (0xffd3f2df), 14.0f, false);
            }
            else if (l.who == "Plan")
            {
                add ("Plan\n", juce::Colour (0xffb58cff), 12.0f, true);
                add (l.text + "\n\n", juce::Colour (0xffd9c6ff), 13.5f, false);
            }
            else if (l.who == "Check")
            {
                add ("Qualia check\n", juce::Colour (0xffb58cff), 12.0f, true);
                add (l.text + "\n\n", juce::Colour (0xffe2d4ff), 13.5f, false);
            }
            else
            {
                add ("Qualia\n", juce::Colour (0xffb58cff), 12.0f, true);
                add (l.text + "\n\n", juce::Colour (0xffd9c6ff), 13.0f, false);
            }
        }
        log.setReadOnly (true);
        log.moveCaretToEnd();
    }

    void refresh()
    {
        juce::String text;   // only to notice a change
        for (const auto& l : st().lines) text << l.who << l.text;
        text << (actions.state && actions.state() ? "m" : "t");
        if (text != shown)
        {
            shown = text;
            rebuildLog();
        }
        const ChangeSet* pending = nullptr;
        const ChangeSet* lastApplied = nullptr;
        for (const auto& s : st().sets)
        {
            if (s.state == ChangeSet::State::proposed) pending = &s;
            if (s.state == ChangeSet::State::applied) lastApplied = &s;
        }
        apply.setEnabled (pending != nullptr);
        reject.setEnabled (pending != nullptr);
        undo.setEnabled (lastApplied != nullptr);
        send.setEnabled (! st().busy);
        if (! styleEdit.hasKeyboardFocus (true))
        {
            const auto saved = st().brief.getProperty ("styleAndReferences", {}).toString();
            if (saved != styleEdit.getText()) styleEdit.setText (saved, false);
        }
        juce::StringArray names;
        for (const auto& a : st().pending) names.add (a.name);
        const auto fileText = note.isNotEmpty() ? note : names.isEmpty() ? juce::String ("No attachments")
                                                                         : "Attached: " + names.joinIntoString (", ");
        files.setColour (juce::Label::textColourId, note.isNotEmpty() ? juce::Colour (0xffffb36b)
                                                     : names.isEmpty() ? juce::Colours::grey : juce::Colour (0xffd9c6ff));
        files.setText (fileText, juce::dontSendNotification);
        files.setTooltip (fileText);
        if ((int) st().pending.size() != shownFiles || note != shownNote)
        {
            shownFiles = (int) st().pending.size(); shownNote = note;
            resized(); repaint();
        }
        status.setText (st().busy ? "The coach is thinking..." : pending ? "A change set is waiting for you." : dictationHint,
                        juce::dontSendNotification);
    }

    bool startedHere = false;
    juce::Label styleLabel;
    juce::TextEditor styleEdit;
    CoachState fallback;   // shown when the project has no Qualia on Stereo Out
    CoachState& st() { auto* s = actions.state ? actions.state() : nullptr; return s != nullptr ? *s : fallback; }
    Actions actions;
    juce::String shown;
    juce::TextEditor log, input;
    juce::String dictationHint, note;
    int shownFiles = -1;
    juce::String shownNote;
    juce::Rectangle<int> pill;
    std::unique_ptr<juce::FileChooser> chooser;
    IconButton attach { "plus", "+", "Attach screenshots, PDFs or text files" },
               paste { "camera.viewfinder", "Shot", "Attach the screenshot on the clipboard (take it with Cmd-Ctrl-Shift-4)" },
               dictate { "mic", "Mic", "Dictate: speak instead of typing (Mac dictation)" },
               send { "arrow.up", "Send", "Send", true };
    juce::TextButton clearFiles { "Clear" };
    juce::Label files;

    juce::TextButton apply { "Apply changes" }, reject { "Reject" }, undo { "Undo last set" };
    juce::Label status;
};

} // namespace qualia
