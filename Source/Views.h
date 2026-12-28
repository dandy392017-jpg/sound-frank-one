#pragma once
#include "Controller.h"

namespace ui
{
    const juce::Colour bg { 0xff1b1e23 }, panel { 0xff252a31 }, line { 0xff383f49 }, text { 0xffd8dde5 },
                       accent { 0xff3fa9f5 }, clip { 0xff4c8f6b }, audioClip { 0xff8a6bb0 }, rec { 0xffd9534f };
}

// stato condiviso tra le viste
struct Session
{
    Engine engine;
    int selectedTrack = 0, selectedClip = -1;
    std::function<void()> changed;            // ridisegna tutto
    std::function<void()> checkpoint;         // salva per Annulla
    std::function<void (int)> select;
    std::function<void (int)> openEditor;     // apre lo strumento della traccia
    std::function<juce::String (const Track&)> inputText;
    std::function<void (int)> pickInput, pickEffect, pluginMenu;

    Track* track()  { return juce::isPositiveAndBelow (selectedTrack, (int) engine.tracks.size())
                               ? engine.tracks[(size_t) selectedTrack].get() : nullptr; }
    Clip* clip()    { auto* t = track(); return t != nullptr && juce::isPositiveAndBelow (selectedClip, (int) t->clips.size())
                               ? &t->clips[(size_t) selectedClip] : nullptr; }
    void modified() { if (changed) changed(); }
};

// ---------------------------------------------------------------- vista tracce (arrangiamento)
class Arrange : public juce::Component, public juce::FileDragAndDropTarget
{
public:
    static constexpr int header = 280, ruler = 28, rowH = 100, btnW = 60;
    std::function<void (const juce::StringArray&)> onFiles;
    bool isInterestedInFileDrag (const juce::StringArray&) override { return true; }
    void filesDropped (const juce::StringArray& f, int, int) override { if (onFiles) onFiles (f); }
    float beatW = 24.0f;
    double first = 0.0;
    int firstRow = 0;

    explicit Arrange (Session& s) : session (s) {}

    float xOf (double beat) const   { return header + (float) (beat - first) * beatW; }
    double beatOf (float x) const   { return juce::jmax (0.0, first + (x - header) / beatW); }
    static double snap (double b)   { return std::floor (b); }

    void paint (juce::Graphics& g) override
    {
        auto& e = session.engine;
        g.fillAll (ui::bg);
        g.setColour (ui::panel); g.fillRect (0, 0, getWidth(), ruler);
        if (e.looping)
        {
            g.setColour (ui::accent.withAlpha (0.35f));
            g.fillRect (juce::Rectangle<float> (xOf (e.loopStart), 0, (float) (e.loopEnd - e.loopStart) * beatW, (float) ruler)
                          .getIntersection ({ (float) header, 0, (float) getWidth(), (float) ruler }));
        }
        g.setFont (juce::FontOptions (12.0f));
        for (int b = (int) first; xOf (b) < getWidth(); ++b)
        {
            if (xOf (b) < header) continue;
            g.setColour (b % 4 == 0 ? ui::line.brighter (0.2f) : ui::line.withAlpha (0.45f));
            g.drawVerticalLine ((int) xOf (b), b % 4 == 0 ? 4.0f : (float) ruler, (float) getHeight());
            if (b % 4 == 0) { g.setColour (ui::text); g.drawText (juce::String (b / 4 + 1), (int) xOf (b) + 4, 3, 40, 16, juce::Justification::left); }
        }
        // nessun lock: le clip cambiano solo in questo stesso thread
        for (int i = firstRow; i < (int) e.tracks.size(); ++i)
        {
            auto& t = *e.tracks[(size_t) i];
            const int y = ruler + (i - firstRow) * rowH;
            if (y > getHeight()) break;
            {
                juce::Graphics::ScopedSaveState save (g);
                g.reduceClipRegion (header, ruler, getWidth() - header, getHeight() - ruler);
                for (int c = 0; c < (int) t.clips.size(); ++c)
                {
                    auto& cl = t.clips[(size_t) c];
                    juce::Rectangle<float> r (xOf (cl.start), (float) y + 3, (float) cl.length * beatW, (float) rowH - 6);
                    g.setColour ((t.isAudio ? ui::audioClip : ui::clip).withAlpha (0.85f));
                    g.fillRoundedRectangle (r, 4.0f);
                    if (i == session.selectedTrack && c == session.selectedClip)
                    { g.setColour (juce::Colours::white); g.drawRoundedRectangle (r.reduced (1), 4.0f, 1.5f); }
                    g.setColour (juce::Colours::white); g.setFont (juce::FontOptions (12.0f));
                    g.drawText (cl.audio != nullptr ? cl.audio->file.getFileName() : juce::String ("MIDI"),
                                r.reduced (6, 2).toNearestInt(), juce::Justification::topLeft);
                    g.setColour (juce::Colours::white.withAlpha (0.8f));
                    if (cl.audio != nullptr)
                    {
                        auto& peaks = cl.audio->peaks;
                        const int w = juce::jmax (1, (int) r.getWidth());
                        const int visible = juce::jmin (w, getWidth() - (int) r.getX());
                        for (int px = juce::jmax (0, header - (int) r.getX()); px < visible; ++px)
                        {
                            const size_t from = (size_t) px * peaks.size() / (size_t) w;
                            const size_t to = juce::jmin (peaks.size(), juce::jmax (from + 1, (size_t) (px + 1) * peaks.size() / (size_t) w));
                            float m = 0;
                            for (size_t k = from; k < to; ++k) m = juce::jmax (m, peaks[k]);
                            m *= r.getHeight() * 0.45f;
                            g.drawVerticalLine ((int) r.getX() + px, r.getCentreY() - m, r.getCentreY() + m + 1);
                        }
                    }
                    else
                        for (auto& n : cl.notes)
                            g.fillRect (r.getX() + (float) n.start * beatW, r.getBottom() - 4 - (r.getHeight() - 8) * n.pitch / 127.0f,
                                        juce::jmax (2.0f, (float) n.length * beatW - 1), 2.0f);
                }
            }
            g.setColour (i == session.selectedTrack ? ui::panel.brighter (0.15f) : ui::panel);
            g.fillRect (0, y, header, rowH - 1);
            g.setColour (t.isAudio ? ui::audioClip : ui::clip); g.fillRect (0, y, 6, rowH - 1);
            g.setColour (juce::Colours::white); g.setFont (juce::FontOptions (16.0f, juce::Font::bold));
            g.drawText (juce::String (i + 1) + ".  " + t.name, 14, y + 6, header - 20, 20, juce::Justification::left);
            g.setColour (ui::text.withAlpha (0.75f)); g.setFont (juce::FontOptions (12.0f));
            juce::String what = t.isAudio ? "AUDIO" + (t.instrument ? " + " + t.instrument->description.name : juce::String())
                          : "MIDI - " + (t.instrument ? t.instrument->description.name : juce::String ("suono interno"));
            for (auto& f : t.effects) what << " + " << f->description.name;
            g.drawText (what, 14, y + 27, header - 20, 16, juce::Justification::left);
            g.setColour (ui::accent.withAlpha (0.18f)); g.fillRoundedRectangle (12.0f, (float) y + 45, (float) header - 20, 19.0f, 3.0f);
            g.setColour (juce::Colours::white);
            g.drawText (session.inputText (t), 18, y + 45, header - 32, 19, juce::Justification::left);
            g.setFont (juce::FontOptions (14.0f));
            const char* lbl[] = { "Muto", "Solo", "Rec", "Ascolta" };
            const bool on[] = { t.mute, t.solo, t.arm, t.monitor };
            const juce::Colour col[] = { juce::Colours::orange, juce::Colours::yellow, ui::rec, juce::Colours::limegreen };
            for (int k = 0; k < (t.isAudio ? 4 : 3); ++k)
            {
                juce::Rectangle<int> r (14 + k * (btnW + 4), y + 69, btnW, 22);
                g.setColour (on[k] ? col[k] : ui::line); g.fillRoundedRectangle (r.toFloat(), 3.0f);
                g.setColour (on[k] ? juce::Colours::black : ui::text); g.drawText (lbl[k], r, juce::Justification::centred);
            }
            g.setColour (juce::Colours::limegreen); g.fillRect (14, y + rowH - 6, (int) (juce::jmin (1.0f, juce::jmax (t.level, t.inputLevel)) * (header - 28)), 4);
            g.setColour (ui::line); g.drawHorizontalLine (y + rowH - 1, 0.0f, (float) getWidth());
        }
        const int below = ruler + juce::jmax (0, (int) e.tracks.size() - firstRow) * rowH;
        if (below < getHeight() - 30)
        {
            g.setColour (ui::text.withAlpha (0.55f)); g.setFont (juce::FontOptions (15.0f));
            g.drawText ("Trascina qui i file audio o MIDI: ognuno diventa una traccia e suonano tutte insieme",
                        header, below, getWidth() - header, 30, juce::Justification::centred);
        }
        const float px = xOf (e.position);
        if (px >= header) { g.setColour (e.recording ? ui::rec : juce::Colours::white); g.fillRect (px, 0.0f, 1.5f, (float) getHeight()); }
    }

    void mouseDown (const juce::MouseEvent& m) override
    {
        auto& e = session.engine;
        dragging = false;
        if (m.y < ruler)
        {
            if (m.x < header) return;
            loopAnchor = snap (beatOf ((float) m.x));
            if (! m.mods.isShiftDown()) e.seek (beatOf ((float) m.x));
            return;
        }
        const int i = firstRow + (m.y - ruler) / rowH;
        if (! juce::isPositiveAndBelow (i, (int) e.tracks.size())) return;
        session.select (i);
        auto& t = *e.tracks[(size_t) i];
        if (m.x < header)
        {
            const int y = (m.y - ruler) % rowH, k = (m.x - 14) / (btnW + 4);
            if (y >= 45 && y < 64) { session.pickInput (i); return; }
            if (y >= 69 && y < 91 && m.x >= 14 && k < (t.isAudio ? 4 : 3) && (m.x - 14) % (btnW + 4) < btnW)
            {
                const juce::ScopedLock sl (e.lock);
                bool& b = k == 0 ? t.mute : (k == 1 ? t.solo : (k == 2 ? t.arm : t.monitor));
                b = ! b;
            }
            session.modified();
            return;
        }
        session.selectedClip = -1;
        const double beat = beatOf ((float) m.x);
        for (int c = 0; c < (int) t.clips.size(); ++c)
            if (beat >= t.clips[(size_t) c].start && beat < t.clips[(size_t) c].start + t.clips[(size_t) c].length)
            { session.selectedClip = c; grab = beat - t.clips[(size_t) c].start; }
        session.modified();
    }

    void mouseDrag (const juce::MouseEvent& m) override
    {
        auto& e = session.engine;
        if (m.getMouseDownY() < ruler)
        {
            if (! m.mods.isShiftDown()) return;
            const double b = snap (beatOf ((float) m.x));
            e.loopStart = juce::jmin (b, loopAnchor); e.loopEnd = juce::jmax (b, loopAnchor) + 1.0; e.looping = true;
            repaint(); return;
        }
        if (auto* c = session.clip(); c != nullptr && m.getMouseDownX() >= header && m.getDistanceFromDragStart() > 4)
        {
            if (! dragging) { session.checkpoint(); dragging = true; }
            const juce::ScopedLock sl (e.lock);
            c->start = juce::jmax (0.0, snap (beatOf ((float) m.x) - grab + 0.5));
            repaint();
        }
    }

    void mouseDoubleClick (const juce::MouseEvent& m) override
    {
        auto* t = session.track();
        if (t == nullptr || m.y < ruler) return;
        if (m.x < header) { session.openEditor (session.selectedTrack); return; }
        if ((t->isAudio && ! t->instrument) || session.clip() != nullptr) return;
        session.checkpoint();
        {
            const juce::ScopedLock sl (session.engine.lock);
            Clip c; c.start = std::floor (beatOf ((float) m.x) / 4.0) * 4.0; c.length = 4;
            t->clips.push_back (std::move (c));
            session.selectedClip = (int) t->clips.size() - 1;
        }
        session.modified();
    }

    void mouseWheelMove (const juce::MouseEvent& m, const juce::MouseWheelDetails& w) override
    {
        if (m.mods.isCommandDown())      beatW = juce::jlimit (4.0f, 160.0f, beatW * (w.deltaY > 0 ? 1.15f : 0.87f));
        else if (m.mods.isShiftDown())   first = juce::jmax (0.0, first - (w.deltaY + w.deltaX) * 16.0);
        else                             firstRow = juce::jlimit (0, juce::jmax (0, (int) session.engine.tracks.size() - 1),
                                                                  firstRow + (w.deltaY < 0 ? 1 : -1));
        repaint();
    }

private:
    Session& session;
    double grab = 0, loopAnchor = 0;
    bool dragging = false;
};

// ---------------------------------------------------------------- piano roll
class PianoRoll : public juce::Component
{
public:
    static constexpr int keys = 44, rowH = 11;
    int top = 84;
    float beatW = 60.0f;
    double grid = 0.25;

    explicit PianoRoll (Session& s) : session (s) {}

    void paint (juce::Graphics& g) override
    {
        g.fillAll (ui::bg);
        auto* c = session.clip();
        if (c == nullptr || c->audio != nullptr)
        {
            g.setColour (ui::text);
            g.drawText ("Fai doppio clic su una traccia MIDI per creare una clip, poi selezionala.", getLocalBounds(), juce::Justification::centred);
            return;
        }
        if (c != shown && ! c->notes.empty())              // centra la vista sulle note della clip
        {
            int lo = 127, hi = 0;
            for (auto& n : c->notes) { lo = juce::jmin (lo, n.pitch); hi = juce::jmax (hi, n.pitch); }
            top = juce::jlimit (20, 127, (lo + hi) / 2 + getHeight() / rowH / 2);
        }
        shown = c;
        for (int row = 0; row * rowH < getHeight(); ++row)
        {
            const int p = top - row;
            if (p < 0) break;
            const bool black = juce::MidiMessage::isMidiNoteBlack (p);
            g.setColour (black ? ui::bg : ui::panel); g.fillRect (keys, row * rowH, getWidth() - keys, rowH - 1);
            g.setColour (black ? juce::Colours::black : juce::Colours::white); g.fillRect (0, row * rowH, keys - 2, rowH - 1);
            if (p % 12 == 0)
            {
                g.setColour (juce::Colours::black); g.setFont (juce::FontOptions (10.0f));
                g.drawText (juce::MidiMessage::getMidiNoteName (p, true, true, 3), 4, row * rowH, keys - 6, rowH, juce::Justification::right);
            }
        }
        for (double b = 0; b <= c->length + 1.0e-9; b += grid)
        {
            g.setColour (std::fmod (b, 1.0) < 1.0e-6 ? ui::line.brighter (0.2f) : ui::line.withAlpha (0.5f));
            g.drawVerticalLine (keys + (int) (b * beatW), 0.0f, (float) getHeight());
        }
        for (auto& n : c->notes)
        {
            g.setColour (ui::clip.brighter (n.velocity * 0.7f));
            g.fillRect (noteRect (n));
        }
    }

    void mouseDown (const juce::MouseEvent& m) override
    {
        auto* c = session.clip();
        hit = -1;
        if (c == nullptr || c->audio != nullptr || m.x < keys) return;
        session.checkpoint();
        const juce::ScopedLock sl (session.engine.lock);
        for (int i = (int) c->notes.size(); --i >= 0;)
            if (noteRect (c->notes[(size_t) i]).contains (m.position))
            {
                if (m.mods.isPopupMenu()) { c->notes.erase (c->notes.begin() + i); repaint(); return; }
                hit = i;
                original = c->notes[(size_t) i];
                resizing = m.x > noteRect (original).getRight() - 6;
                return;
            }
        if (m.mods.isPopupMenu()) return;
        const double start = std::floor ((m.x - keys) / beatW / grid) * grid;
        if (start >= c->length) return;
        c->notes.push_back ({ start, grid, juce::jlimit (0, 127, top - m.y / rowH), 0.8f, 1 });
        hit = (int) c->notes.size() - 1; original = c->notes.back(); resizing = true;
        repaint();
    }

    void mouseDrag (const juce::MouseEvent& m) override
    {
        auto* c = session.clip();
        if (c == nullptr || ! juce::isPositiveAndBelow (hit, (int) c->notes.size())) return;
        const juce::ScopedLock sl (session.engine.lock);
        auto& n = c->notes[(size_t) hit];
        const double d = std::round (m.getDistanceFromDragStartX() / beatW / grid) * grid;
        if (resizing) n.length = juce::jmax (grid, original.length + d);
        else
        {
            n.start = juce::jlimit (0.0, c->length - grid, original.start + d);
            n.pitch = juce::jlimit (0, 127, original.pitch - (int) std::round (m.getDistanceFromDragStartY() / (double) rowH));
        }
        repaint();
    }
    void mouseUp (const juce::MouseEvent&) override { session.modified(); }

    void mouseWheelMove (const juce::MouseEvent& m, const juce::MouseWheelDetails& w) override
    {
        if (m.mods.isCommandDown()) beatW = juce::jlimit (16.0f, 240.0f, beatW * (w.deltaY > 0 ? 1.15f : 0.87f));
        else top = juce::jlimit (20, 127, top + (w.deltaY > 0 ? 3 : -3));
        repaint();
    }

private:
    Session& session;
    int hit = -1;
    const Clip* shown = nullptr;
    bool resizing = false;
    Note original;
    juce::Rectangle<float> noteRect (const Note& n) const
    {
        return { keys + (float) n.start * beatW, (float) ((top - n.pitch) * rowH), juce::jmax (3.0f, (float) n.length * beatW - 1), rowH - 1.0f };
    }
};

// ---------------------------------------------------------------- mixer
class Mixer : public juce::Component
{
public:
    explicit Mixer (Session& s) : session (s) {}

    struct Strip : public juce::Component
    {
        juce::Label name;
        juce::Slider pan { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
        juce::Slider fader { juce::Slider::LinearVertical, juce::Slider::TextBoxBelow };
        juce::TextButton mute { "M" }, solo { "S" }, arm { "R" };
        juce::TextButton input, fx { "+ VST / preset" }, listen { "Ascolta" };
        float level = 0;
        Strip()
        {
            for (auto* c : std::initializer_list<juce::Component*> { &name, &pan, &fader, &mute, &solo, &arm, &input, &fx, &listen }) addAndMakeVisible (c);
            listen.setClickingTogglesState (true);
            listen.setColour (juce::TextButton::buttonOnColourId, juce::Colours::green);
            name.setJustificationType (juce::Justification::centred);
            pan.setRange (-1, 1); pan.setDoubleClickReturnValue (true, 0);
            fader.setRange (0, 1);
            fader.textFromValueFunction = [] (double v) { return v <= 0 ? juce::String ("-inf") : juce::String (faderToDb ((float) v), 1) + " dB"; };
            fader.updateText();
            for (auto* b : { &mute, &solo, &arm }) b->setClickingTogglesState (true);
            mute.setColour (juce::TextButton::buttonOnColourId, juce::Colours::orange);
            solo.setColour (juce::TextButton::buttonOnColourId, juce::Colours::goldenrod);
            arm.setColour (juce::TextButton::buttonOnColourId, ui::rec);
        }
        void resized() override
        {
            auto r = getLocalBounds().reduced (3);
            name.setBounds (r.removeFromTop (18));
            input.setBounds (r.removeFromTop (22).reduced (0, 1));
            fx.setBounds (r.removeFromTop (22).reduced (0, 1));
            listen.setBounds (r.removeFromTop (22).reduced (0, 1));
            pan.setBounds (r.removeFromTop (38));
            auto b = r.removeFromTop (20); const int w = b.getWidth() / 3;
            mute.setBounds (b.removeFromLeft (w)); solo.setBounds (b.removeFromLeft (w)); arm.setBounds (b);
            fader.setBounds (r.withTrimmedRight (8));
        }
        void paint (juce::Graphics& g) override
        {
            g.fillAll (ui::panel);
            const int h = juce::jmax (0, fader.getHeight() - 24);
            const int v = (int) (juce::jmin (1.0f, level) * h);
            g.setColour (ui::clip); g.fillRect (getWidth() - 9, getHeight() - 24 - v, 4, v);
        }
    };

    // ricostruisce se cambia il numero di tracce, altrimenti aggiorna i valori
    void refresh()
    {
        auto& e = session.engine;
        const int n = (int) e.tracks.size() + 1;
        if (strips.size() != n)
        {
            strips.clear();
            for (int i = 0; i < n; ++i)
            {
                auto* s = strips.add (new Strip());
                addAndMakeVisible (s);
                const bool isMaster = i == n - 1;
                if (isMaster)
                {
                    s->pan.setVisible (false); s->mute.setVisible (false); s->solo.setVisible (false); s->arm.setVisible (false);
                    s->input.setVisible (false); s->fx.setVisible (false); s->listen.setVisible (false);
                    s->fader.onValueChange = [this, s] { session.engine.master = (float) s->fader.getValue(); };
                    continue;
                }
                auto set = [this, i] (auto fn) { const juce::ScopedLock sl (session.engine.lock);
                                                 if (i < (int) session.engine.tracks.size()) fn (*session.engine.tracks[(size_t) i]); };
                s->fader.onValueChange = [set, s] { set ([s] (Track& t) { t.volume = (float) s->fader.getValue(); }); };
                s->pan.onValueChange   = [set, s] { set ([s] (Track& t) { t.pan = (float) s->pan.getValue(); }); };
                s->mute.onClick = [set, s] { set ([s] (Track& t) { t.mute = s->mute.getToggleState(); }); };
                s->solo.onClick = [set, s] { set ([s] (Track& t) { t.solo = s->solo.getToggleState(); }); };
                s->arm.onClick  = [set, s] { set ([s] (Track& t) { t.arm = s->arm.getToggleState(); }); };
                s->listen.onClick = [set, s] { set ([s] (Track& t) { t.monitor = s->listen.getToggleState(); }); };
                s->input.onClick = [this, i] { session.pickInput (i); };
                s->fx.onClick = [this, i] { session.select (i); session.pluginMenu (i); };
            }
            resized();
        }
        for (int i = 0; i < strips.size(); ++i)
        {
            auto& s = *strips[i];
            if (i == strips.size() - 1)
            {
                s.name.setText ("MASTER", juce::dontSendNotification);
                s.fader.setValue (e.master, juce::dontSendNotification);
                s.level = e.masterLevel;
            }
            else
            {
                auto& t = *e.tracks[(size_t) i];
                s.name.setText (t.name, juce::dontSendNotification);
                s.name.setColour (juce::Label::backgroundColourId, i == session.selectedTrack ? ui::accent.withAlpha (0.4f) : ui::panel);
                s.fader.setValue (t.volume, juce::dontSendNotification);
                s.pan.setValue (t.pan, juce::dontSendNotification);
                s.mute.setToggleState (t.mute, juce::dontSendNotification);
                s.solo.setToggleState (t.solo, juce::dontSendNotification);
                s.arm.setToggleState (t.arm, juce::dontSendNotification);
                s.level = juce::jmax (t.level, t.inputLevel);
                s.input.setButtonText (session.inputText (t));
                s.listen.setVisible (t.isAudio);
                s.listen.setToggleState (t.monitor, juce::dontSendNotification);
                const int plugins = (int) t.effects.size() + (t.instrument ? 1 : 0);
                s.fx.setButtonText (plugins == 0 ? juce::String ("+ VST / preset") : "VST: " + juce::String (plugins) + " / preset");
            }
            s.repaint();
        }
    }
    void resized() override
    {
        for (int i = 0; i < strips.size(); ++i) strips[i]->setBounds (i * 124, 0, 122, getHeight());
    }
    void paint (juce::Graphics& g) override { g.fillAll (ui::bg); }

private:
    Session& session;
    juce::OwnedArray<Strip> strips;
};
