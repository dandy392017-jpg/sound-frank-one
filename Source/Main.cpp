#include "Views.h"

#ifndef JUCE_PLUGINHOST_VST
 #define JUCE_PLUGINHOST_VST 0
#endif

// ---------------------------------------------------------------- scansione plugin in un processo separato
// Se un plugin va in crash durante la scansione, cade solo il processo figlio.
struct SafeScanner : public juce::KnownPluginList::CustomScanner
{
    bool findPluginTypesFor (juce::AudioPluginFormat& format, juce::OwnedArray<juce::PluginDescription>& result,
                             const juce::String& file) override
    {
        juce::TemporaryFile out (".xml");
        juce::ChildProcess child;
        const auto exe = juce::File::getSpecialLocation (juce::File::currentExecutableFile).getFullPathName();
        if (! child.start (juce::StringArray { exe, "--scan", format.getName(), file, out.getFile().getFullPathName() }, 0))
            return false;
        const auto start = juce::Time::getMillisecondCounter();
        while (child.isRunning())
        {
            if (shouldExit() || juce::Thread::currentThreadShouldExit() || juce::Time::getMillisecondCounter() - start > 120000) { child.kill(); return false; }
            juce::Thread::sleep (20);
        }
        auto xml = juce::parseXML (out.getFile());
        if (xml == nullptr) return false;              // crash: finisce nella lista nera
        for (auto* e : xml->getChildIterator())
        {
            auto d = std::make_unique<juce::PluginDescription>();
            if (d->loadFromXml (*e)) result.add (d.release());
        }
        return true;
    }
};

static void scanChild (const juce::StringArray& args)
{
    juce::AudioPluginFormatManager fm;
    juce::addDefaultFormatsToManager (fm);
    juce::XmlElement xml ("PLUGINS");
    for (auto* f : fm.getFormats())
        if (f->getName() == args[1])
        {
            juce::OwnedArray<juce::PluginDescription> found;
            f->findAllTypesForFile (found, args[2]);
            for (auto* d : found) xml.addChildElement (d->createXml().release());
        }
    xml.writeTo (juce::File (args[3]));
}

// ---------------------------------------------------------------- finestra di un plugin
class PluginWindow : public juce::DocumentWindow
{
public:
    PluginWindow (juce::AudioPluginInstance& p, std::function<void()> onFocus, std::function<void (PluginWindow*)> onClose)
        : DocumentWindow (p.getName() + " - Sound Frank One", ui::panel, DocumentWindow::closeButton | DocumentWindow::minimiseButton),
          plugin (p), focus (std::move (onFocus)), close (std::move (onClose))
    {
        juce::AudioProcessorEditor* ed = p.hasEditor() ? p.createEditorIfNeeded() : nullptr;
        if (ed == nullptr) ed = new juce::GenericAudioProcessorEditor (p);
        setUsingNativeTitleBar (true);
        setContentOwned (ed, true);
        setResizable (ed->isResizable(), false);
        centreWithSize (getWidth(), getHeight());
        setVisible (true);
    }
    ~PluginWindow() override { clearContentComponent(); }
    void closeButtonPressed() override { close (this); }
    void activeWindowStatusChanged() override { DocumentWindow::activeWindowStatusChanged(); if (isActiveWindow() && focus) focus(); }
    juce::AudioPluginInstance& plugin;
private:
    std::function<void()> focus;
    std::function<void (PluginWindow*)> close;
};

// ---------------------------------------------------------------- ricerca automatica dei VST3
struct AutoScan : public juce::Thread
{
    AutoScan (juce::AudioPluginFormatManager& f, juce::KnownPluginList& k) : Thread ("scansione"), formats (f), known (k) {}
    ~AutoScan() override { stopThread (10000); }
    void run() override
    {
        for (auto* format : formats.getFormats())
        {
            if (format->getName() != "VST3") continue;
            juce::PluginDirectoryScanner scanner (known, *format, format->getDefaultLocationsToSearch(), true, juce::File());
            juce::String name;
            while (! threadShouldExit())
            {
                { const juce::ScopedLock sl (lock); current = scanner.getNextPluginFileThatWillBeScanned(); }
                if (! scanner.scanNextFile (true, name)) break;
            }
        }
    }
    juce::String getCurrent() { const juce::ScopedLock sl (lock); return current; }
    juce::AudioPluginFormatManager& formats;
    juce::KnownPluginList& known;
    juce::CriticalSection lock;
    juce::String current;
};

// ---------------------------------------------------------------- finestra principale
class MainView : public juce::Component, public juce::MenuBarModel, public HostActions, private juce::Timer
{
public:
    MainView()
    {
        juce::PropertiesFile::Options o;
        o.applicationName = "SoundFrankOne"; o.filenameSuffix = ".settings";
        o.folderName = "SoundFrankOne"; o.osxLibrarySubFolder = "Application Support";
        props.setStorageParameters (o);

        juce::addDefaultFormatsToManager (formats);
        known.setCustomScanner (std::make_unique<SafeScanner>());
        if (auto x = settings().getXmlValue ("plugins")) known.recreateFromXml (*x);
        if (auto x = settings().getXmlValue ("bindings")) controller.loadBindings (*x);

        session.changed = [this] { refresh(); };
        session.inputText = [this] (const Track& t) { return inputText (t); };
        session.pickInput = [this] (int i) { pickInput (i); };
        session.pickEffect = [this] (int i) { selectTrack (i); pickPlugin (false); };
        session.pluginMenu = [this] (int i) { selectTrack (i); openPluginMenu(); };
        session.checkpoint = [this] { pushUndo(); };
        session.select = [this] (int i) { selectTrack (i); };
        session.openEditor = [this] (int i) { openInstrument (i); };
        session.engine.onChange = [this] { refresh(); };

        addAndMakeVisible (menu); menu.setModel (this);
        auto button = [this] (juce::TextButton& b, std::function<void()> fn)
        { addAndMakeVisible (b); b.onClick = std::move (fn); b.setWantsKeyboardFocus (false); };
        button (bAddAudio, [this] { session.engine.addTrack (true); selectTrack ((int) session.engine.tracks.size() - 1); });
        button (bAddMidi,  [this] { session.engine.addTrack (false); selectTrack ((int) session.engine.tracks.size() - 1); });
        button (bImport,   [this] { importFile(); });
        arrange.onFiles = [this] (const juce::StringArray& files) { for (auto& f : files) addFile (juce::File (f)); };
        button (bMini,     [this] { setMiniLab (! controller.miniLab); });
        controller.miniLab = settings().getBoolValue ("miniLab", false);
        button (bQuiet,    [this] { stopWhistle(); });
        bQuiet.setColour (juce::TextButton::buttonColourId, ui::rec.darker (0.4f));
        button (bRew,  [this] { perform (Act::Rewind, 0, 1, 0); });
        button (bStop, [this] { perform (Act::Stop, 0, 1, 0); });
        button (bPlay, [this] { perform (Act::Play, 0, 1, 0); });
        button (bRec,  [this] { perform (Act::Record, 0, 1, 0); });
        button (bFwd,  [this] { perform (Act::Forward, 0, 1, 0); });
        button (bLoop, [this] { perform (Act::Loop, 0, 1, 0); });
        button (bClick,[this] { perform (Act::Metronome, 0, 1, 0); });
        button (bInstr,[this] { pickPlugin (true); });
        button (bFx,   [this] { pickPlugin (false); });
        button (bOpen, [this] { openPluginMenu(); });

        addAndMakeVisible (tempo);
        tempo.setSliderStyle (juce::Slider::IncDecButtons); tempo.setRange (20, 300, 0.1);
        tempo.setValue (session.engine.bpm, juce::dontSendNotification);
        tempo.setTextValueSuffix (" BPM");
        tempo.onValueChange = [this] { session.engine.bpm = tempo.getValue(); };
        addAndMakeVisible (clock); clock.setFont (juce::FontOptions (20.0f)); clock.setJustificationType (juce::Justification::centred);
        addAndMakeVisible (status);

        addAndMakeVisible (arrange);
        addAndMakeVisible (tabs);
        monitorBox.setMultiLine (true); monitorBox.setReadOnly (true);
        monitorBox.setFont (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 13.0f, juce::Font::plain));
        mixerView.setViewedComponent (&mixer, false);
        tabs.addTab ("Mixer", ui::bg, &mixerView, false);
        tabs.addTab ("Piano Roll", ui::bg, &piano, false);
        tabs.addTab ("Monitor MIDI", ui::bg, &monitorBox, false);
        tabs.addTab ("Tastiera", ui::bg, &keyboard, false);
        keyboardState.addListener (&screenKeys);

        if (auto x = settings().getXmlValue ("audio")) devices.initialise (32, 2, x.get(), true);
        else devices.initialiseWithDefaultDevices (32, 2);
        devices.addAudioCallback (&session.engine);

        controller.refreshDevices();
        midiList = juce::MidiDeviceListConnection::make ([this] { controller.refreshDevices(); });

        addChildComponent (bSkip); addChildComponent (bEnd);
        bSkip.onClick = [this] { controller.cancelLearn(); nextStep(); };
        bEnd.onClick = [this] { endGuide(); };

        newProject();
        setSize (1280, 800);
        setWantsKeyboardFocus (true);
        startTimerHz (30);
    }

    ~MainView() override
    {
        stopTimer();
        autoScan.reset();
        midiList.reset();
        controller.closeAll();
        keyboardState.removeListener (&screenKeys);
        menu.setModel (nullptr);
        windows.clear();
        devices.removeAudioCallback (&session.engine);
        session.engine.finishRecording();
        saveSettings();
    }

    // ---------------- comandi (tastiera, mouse, Oxygen Pro)
    void perform (Act::Type a, int strip, float value, int delta) override
    {
        auto& e = session.engine;
        const int count = (int) e.tracks.size();
        auto withTrack = [&] (auto fn) { const juce::ScopedLock sl (e.lock); if (juce::isPositiveAndBelow (strip, count)) fn (*e.tracks[(size_t) strip]); };
        switch (a)
        {
            case Act::Play:        e.play(); break;
            case Act::Stop:        e.stop(); break;
            case Act::Record:
                if (! e.recording)
                {
                    pushUndo();
                    bool armed = false;
                    for (auto& t : e.tracks) armed = armed || t->arm;
                    if (! armed) if (auto* t = session.track()) t->arm = true;
                }
                e.toggleRecord(); break;
            case Act::Loop:        e.looping = ! e.looping; break;
            case Act::Rewind:      e.seek (std::ceil (e.position / 4.0 - 1.0) * 4.0); break;
            case Act::Forward:     e.seek (std::floor (e.position / 4.0 + 1.0) * 4.0); break;
            case Act::Metronome:   e.metronome = ! e.metronome; break;
            case Act::Undo:        undo (false); break;
            case Act::Redo:        undo (true); break;
            case Act::Save:        save (false); break;
            case Act::Quantize:    quantize(); break;
            case Act::View:        tabs.setCurrentTabIndex ((tabs.getCurrentTabIndex() + 1) % 2); break;
            case Act::TrackPrev:   selectTrack (session.selectedTrack - 1); break;
            case Act::TrackNext:   selectTrack (session.selectedTrack + 1); break;
            case Act::BankPrev:    controller.bank = juce::jmax (0, controller.bank - 1); break;
            case Act::BankNext:    if ((controller.bank + 1) * 8 < count) ++controller.bank; break;
            case Act::OpenPlugin:  openInstrument (session.selectedTrack); break;
            case Act::Panic:       e.panic(); break;
            case Act::AddMarker:   log ("Marcatore a battuta " + juce::String ((int) e.position / 4 + 1)); break;
            case Act::Master:      e.master = juce::jlimit (0.0f, 1.0f, delta != 0 ? e.master + delta * 0.01f : value); break;
            case Act::Volume:      withTrack ([&] (Track& t) { t.volume = juce::jlimit (0.0f, 1.0f, delta != 0 ? t.volume + delta * 0.01f : value); }); break;
            case Act::Pan:         withTrack ([&] (Track& t) { t.pan = juce::jlimit (-1.0f, 1.0f, delta != 0 ? t.pan + delta * 0.03f : value * 2.0f - 1.0f); }); break;
            case Act::Param:       setParameter (strip, value, delta); break;
            case Act::Arm:         withTrack ([] (Track& t) { t.arm = ! t.arm; }); break;
            case Act::Solo:        withTrack ([] (Track& t) { t.solo = ! t.solo; }); break;
            case Act::Mute:        withTrack ([] (Track& t) { t.mute = ! t.mute; }); break;
            case Act::Select:      selectTrack (strip); break;
            case Act::MlKnob: case Act::MlFader: case Act::MlEncoder: case Act::MlClick:
                controller.miniLabControl (a, strip, value, delta); break;
            case Act::NumTypes:    break;
        }
        if (! Act::isContinuous (a) && a != Act::MlClick) refresh();
    }

    void monitor (const juce::String& text) override { log (text); }

    // parametri del plugin in primo piano (o dello strumento della traccia selezionata)
    juce::AudioPluginInstance* focusedPlugin()
    {
        for (auto* w : windows) if (&w->plugin == focused) return focused;
        if (auto* t = session.track()) if (t->instrument) return t->instrument->instance.get();
        return nullptr;
    }

    void setParameter (int index, float value, int delta)
    {
        auto* p = focusedPlugin();
        if (p == nullptr) return;
        juce::Array<juce::AudioProcessorParameter*> list;
        for (auto* param : p->getParameters())
            if (param->isAutomatable() && ! param->getName (64).startsWithIgnoreCase ("MIDI CC")) list.add (param);
        if (! juce::isPositiveAndBelow (index, list.size())) return;
        auto* q = list[index];
        const float v = juce::jlimit (0.0f, 1.0f, delta != 0 ? q->getValue() + delta * 0.01f : value);
        q->beginChangeGesture(); q->setValueNotifyingHost (v); q->endChangeGesture();
        status.setText (p->getName() + " - " + q->getName (40) + ": " + q->getCurrentValueAsText(), juce::dontSendNotification);
        statusHold = 60;
    }

    void selectTrack (int i)
    {
        const int n = (int) session.engine.tracks.size();
        if (n == 0) return;
        i = juce::jlimit (0, n - 1, i);
        if (i != session.selectedTrack) { session.selectedTrack = i; session.selectedClip = -1; session.engine.panic(); }
        controller.selectedTrack = i;
        controller.bank = i / 8;
        refresh();
    }

    void refresh() { arrange.repaint(); piano.repaint(); mixer.refresh(); resizeMixer(); }

    void setMiniLab (bool on)
    {
        controller.miniLab = on;
        settings().setValue ("miniLab", on);
        log (on ? "Modalita' MiniLab 3: manopole 1-8, fader 1-4 ed encoder vanno allo strumento"
                : "Modalita' MiniLab 3 spenta: i controlli comandano la DAW");
    }

    // spegne l'ascolto dei microfoni (causa tipica del fischio) e le note rimaste appese
    void stopWhistle()
    {
        {
            const juce::ScopedLock sl (session.engine.lock);
            for (auto& t : session.engine.tracks) t->monitor = false;
        }
        session.engine.panic();
        log ("Ascolto spento su tutte le tracce e note fermate.");
        refresh();
    }

    // ---------------- ingressi
    juce::StringArray audioInputs()
    {
        juce::StringArray names;
        if (auto* d = devices.getCurrentAudioDevice())
        {
            const auto all = d->getInputChannelNames();
            const auto active = d->getActiveInputChannels();
            for (int i = 0; i < all.size(); ++i) if (active[i]) names.add (all[i]);
        }
        return names;
    }
    juce::StringArray midiKeyboards()
    {
        juce::StringArray names;
        for (auto& n : controller.connectedNames()) if (! Controller::isControlPort (n)) names.add (n);
        return names;
    }
    juce::String inputText (const Track& t)
    {
        if (t.isAudio)
        {
            const auto in = audioInputs();
            if (t.input < 0) return "Ingresso: nessuno";
            if (t.input >= in.size()) return "Ingresso: non disponibile";
            return "Mic/In: " + in[t.input] + (t.stereoInput ? " (stereo)" : "");
        }
        if (t.midiInput.isNotEmpty()) return "MIDI: " + t.midiInput;
        const auto k = midiKeyboards();
        return "MIDI: " + (k.isEmpty() ? juce::String ("nessuna tastiera") : k.joinIntoString (", "));
    }
    void pickInput (int i)
    {
        if (! juce::isPositiveAndBelow (i, (int) session.engine.tracks.size())) return;
        selectTrack (i);
        auto* t = session.engine.tracks[(size_t) i].get();
        juce::PopupMenu m;
        auto set = [this, i] (std::function<void (Track&)> fn)
        {
            const juce::ScopedLock sl (session.engine.lock);
            if (i < (int) session.engine.tracks.size()) fn (*session.engine.tracks[(size_t) i]);
        };
        if (t->isAudio)
        {
            const auto in = audioInputs();
            m.addSectionHeader ("Ingresso audio della traccia");
            m.addItem ("Nessuno", true, t->input < 0, [set] { set ([] (Track& x) { x.input = -1; }); });
            for (int c = 0; c < in.size(); ++c)
                m.addItem (in[c], true, t->input == c && ! t->stereoInput, [set, c] { set ([c] (Track& x) { x.input = c; x.stereoInput = false; }); });
            for (int c = 0; c + 1 < in.size(); c += 2)
                m.addItem ("Stereo: " + in[c] + " + " + in[c + 1], true, t->input == c && t->stereoInput,
                           [set, c] { set ([c] (Track& x) { x.input = c; x.stereoInput = true; }); });
            if (in.isEmpty()) m.addItem (-1, "Nessun microfono attivo: controlla la scheda audio", false);
        }
        else
        {
            m.addSectionHeader ("Tastiera / dispositivo MIDI della traccia");
            m.addItem ("Tutti i dispositivi", true, t->midiInput.isEmpty(), [set] { set ([] (Track& x) { x.midiInput.clear(); }); });
            for (auto& n : midiKeyboards())
                m.addItem (n, true, t->midiInput == n, [set, n] { set ([n] (Track& x) { x.midiInput = n; }); });
        }
        m.addSeparator();
        m.addItem ("Impostazioni scheda audio e MIDI...", [this] { showAudioSettings(); });
        m.showMenuAsync (juce::PopupMenu::Options());
    }

    void showAudioSettings()
    {
        auto* s = new juce::AudioDeviceSelectorComponent (devices, 0, 32, 2, 2, false, false, true, false);
        s->setSize (520, 480);
        juce::DialogWindow::LaunchOptions o;
        o.content.setOwned (s); o.dialogTitle = "Scheda audio"; o.dialogBackgroundColour = ui::panel;
        o.launchAsync();
    }

    // ---------------- preset dei plugin
    bool writePreset (juce::AudioPluginInstance& p, const juce::File& f)
    {
        juce::MemoryBlock data;
        if (f.hasFileExtension ("vstpreset"))
        {
            if (auto* v3 = p.getVST3Client()) data = v3->getPreset();
        }
        else p.getStateInformation (data);
        return data.getSize() > 0 && f.replaceWithData (data.getData(), data.getSize());
    }
    bool readPreset (juce::AudioPluginInstance& p, const juce::File& f)
    {
        juce::MemoryBlock data;
        if (! f.loadFileAsData (data) || data.getSize() == 0) return false;
        const juce::ScopedLock sl (p.getCallbackLock());
        if (f.hasFileExtension ("vstpreset"))
        {
            auto* v3 = p.getVST3Client();
            return v3 != nullptr && v3->setPreset (data);
        }
        p.setStateInformation (data.getData(), (int) data.getSize());
        return true;
    }
    void presetDialog (juce::AudioPluginInstance* p, bool saving)
    {
        choose (saving ? "Salva preset" : "Carica preset", "*.vstpreset;*.sf1preset", saving, [this, p, saving] (juce::File f)
        {
            bool stillThere = false;
            for (auto& t : session.engine.tracks)
            {
                if (t->instrument && t->instrument->instance.get() == p) stillThere = true;
                for (auto& fx : t->effects) stillThere = stillThere || fx->instance.get() == p;
            }
            if (! stillThere) return;
            if (saving && ! f.hasFileExtension ("vstpreset;sf1preset")) f = f.withFileExtension ("sf1preset");
            const bool ok = saving ? writePreset (*p, f) : readPreset (*p, f);
            log (ok ? juce::String (saving ? "Preset salvato: " : "Preset caricato: ") + f.getFileName() : juce::String ("Preset non riuscito."));
        });
    }

    // ---------------- plugin
    void startAutoScan()
    {
        if (autoScan != nullptr) return;
        log ("Cerco i plugin VST3 installati...");
        autoScan = std::make_unique<AutoScan> (formats, known);
        autoScan->startThread();
    }

    // ---------------- configurazione guidata della tastiera (funziona in qualsiasi modalita')
    void startGuide()
    {
        controller.cancelLearn();
        controller.clearBindings();
        controller.guided = true;
        steps = { { Act::Play, 0 }, { Act::Stop, 0 }, { Act::Record, 0 }, { Act::Loop, 0 }, { Act::Rewind, 0 }, { Act::Forward, 0 } };
        for (int i = 0; i < 8; ++i) steps.push_back ({ Act::Volume, i });
        steps.push_back ({ Act::Master, 0 });
        for (int i = 0; i < 8; ++i) steps.push_back ({ Act::Param, i });
        runSteps();
    }
    void startMiniGuide()
    {
        controller.cancelLearn();
        controller.clearBindings();
        controller.guided = true;
        setMiniLab (true);
        steps.clear();
        for (int i = 0; i < 8; ++i) steps.push_back ({ Act::MlKnob, i });
        for (int i = 0; i < 4; ++i) steps.push_back ({ Act::MlFader, i });
        steps.push_back ({ Act::MlEncoder, 0 });
        steps.push_back ({ Act::MlClick, 0 });
        runSteps();
    }
    void runSteps()
    {
        step = -1;
        bSkip.setVisible (true); bEnd.setVisible (true);
        resized();
        nextStep();
    }
    void nextStep()
    {
        if (! controller.guided) return;
        if (++step >= (int) steps.size()) { endGuide(); return; }
        const auto [a, s] = steps[(size_t) step];
        controller.learn (a, s);
        juce::String what = Act::name (a);
        if (a == Act::Volume) what = "FADER " + juce::String (s + 1);
        if (a == Act::Param)  what = "MANOPOLA " + juce::String (s + 1);
        if (a == Act::Master) what = "FADER 9 (master)";
        if (a == Act::MlKnob)    what = "MANOPOLA " + juce::String (s + 1);
        if (a == Act::MlFader)   what = "FADER " + juce::String (s + 1);
        if (a == Act::MlEncoder) what = "GIRA l'encoder";
        if (a == Act::MlClick)   what = "PREMI l'encoder";
        guideText = "Passo " + juce::String (step + 1) + " di " + juce::String ((int) steps.size())
                      + ": muovi o premi sulla tastiera  ->  " + what;
    }
    void endGuide()
    {
        controller.guided = false;
        controller.cancelLearn();
        bSkip.setVisible (false); bEnd.setVisible (false);
        resized();
        saveSettings();
        log ("Configurazione della tastiera salvata.");
    }

    void scanPlugins()
    {
        auto* list = new juce::PluginListComponent (formats, known,
                         settings().getFile().getSiblingFile ("plugin-in-crash.txt"), &settings(), true);
        list->setNumberOfThreadsForScanning (1);
        list->setSize (800, 550);
        juce::DialogWindow::LaunchOptions o;
        o.content.setOwned (list);
        o.dialogTitle = "Plugin (Opzioni > Scan for new or updated...)";
        o.dialogBackgroundColour = ui::panel;
        o.launchAsync();
    }

    void pickPlugin (bool instrument)
    {
        auto* t = session.track();
        if (instrument && t == nullptr) { log ("Seleziona una traccia."); return; }
        juce::Array<juce::PluginDescription> types;
        for (auto& d : known.getTypes()) if (d.isInstrument == instrument) types.add (d);
        juce::PopupMenu m;
        m.addItem (1000000, "Cerca plugin installati...");
        m.addSeparator();
        juce::KnownPluginList::addToMenu (m, types, juce::KnownPluginList::sortByManufacturer);
        const int target = session.selectedTrack;
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (instrument ? bInstr : bFx),
            [this, types, instrument, target] (int r)
            {
                if (r == 1000000) { scanPlugins(); return; }
                const int i = juce::KnownPluginList::getIndexChosenByMenu (types, r);
                if (i >= 0) loadPlugin (types[i], instrument, target);
            });
    }

    std::unique_ptr<PluginSlot> makeSlot (const juce::PluginDescription& d, juce::String& error)
    {
        auto slot = std::make_unique<PluginSlot>();
        slot->description = d;
        slot->instance = formats.createPluginInstance (d, session.engine.sampleRate, session.engine.blockSize, error);
        if (slot->instance == nullptr) return nullptr;
        session.engine.prepare (*slot);
        return slot;
    }

    bool loadPlugin (const juce::PluginDescription& d, bool instrument, int trackIndex)
    {
        juce::String error;
        auto slot = makeSlot (d, error);
        if (slot == nullptr) { log ("Errore caricando " + d.name + ": " + error); return false; }
        auto& e = session.engine;
        if (! juce::isPositiveAndBelow (trackIndex, (int) e.tracks.size())) return false;
        auto& t = *e.tracks[(size_t) trackIndex];
        if (instrument)
        {
            if (t.instrument) closeWindows (t.instrument->instance.get());
            std::unique_ptr<PluginSlot> old;
            const juce::ScopedLock sl (e.lock);
            old = std::move (t.instrument);
            t.instrument = std::move (slot);
            if (! t.isAudio) t.name = d.name;
        }
        else { const juce::ScopedLock sl (e.lock); t.effects.push_back (std::move (slot)); }
        log ("Caricato " + d.name + " (" + d.pluginFormatName + ")");
        refresh();
        if (instrument) openInstrument (trackIndex);
        return true;
    }

    void openInstrument (int i)
    {
        if (! juce::isPositiveAndBelow (i, (int) session.engine.tracks.size())) return;
        auto& t = *session.engine.tracks[(size_t) i];
        if (t.instrument) openWindow (*t.instrument->instance);
    }

    void openWindow (juce::AudioPluginInstance& p)
    {
        focused = &p;
        controller.knobMode = KnobMode::Device; controller.paramPage = 0;
        for (auto* w : windows) if (&w->plugin == &p) { w->toFront (true); return; }
        windows.add (new PluginWindow (p,
            [this, ptr = &p]
            {
                focused = ptr;
                auto& tr = session.engine.tracks;
                for (int i = 0; i < (int) tr.size(); ++i)
                    if (tr[(size_t) i]->instrument && tr[(size_t) i]->instrument->instance.get() == ptr) selectTrack (i);
            },
            [self = juce::Component::SafePointer<MainView> (this)] (PluginWindow* w)
            {
                juce::MessageManager::callAsync ([safe = self, win = juce::Component::SafePointer<PluginWindow> (w)]
                {
                    if (safe == nullptr || win == nullptr) return;
                    safe->windows.removeObject (win.getComponent());
                    if (safe->windows.isEmpty()) safe->controller.knobMode = KnobMode::Pan;
                });
            }));
        log ("Plugin aperto: " + p.getName() + " - le manopole ora ne controllano i parametri");
    }

    void closeWindows (juce::AudioPluginInstance* p)
    {
        for (int i = windows.size(); --i >= 0;) if (&windows[i]->plugin == p) windows.remove (i);
        if (focused == p) focused = nullptr;
    }

    void openPluginMenu()
    {
        auto* t = session.track();
        if (t == nullptr) return;
        const int ti = session.selectedTrack;
        juce::PopupMenu m;
        m.addItem ("Aggiungi effetto VST...", [this] { pickPlugin (false); });
        m.addItem ("Scegli strumento VST...", [this] { pickPlugin (true); });
        m.addSeparator();
        auto entry = [this, &m] (const juce::String& title, juce::AudioPluginInstance* p, juce::PopupMenu sub)
        {
            sub.addItem ("Apri finestra", [this, p] { openWindow (*p); });
            sub.addItem ("Carica preset da file...", [this, p] { presetDialog (p, false); });
            sub.addItem ("Salva preset su file...", [this, p] { presetDialog (p, true); });
            if (p->getNumPrograms() > 1)
            {
                juce::PopupMenu programs;
                for (int i = 0; i < juce::jmin (512, p->getNumPrograms()); ++i)
                    programs.addItem (p->getProgramName (i), true, p->getCurrentProgram() == i, [p, i] { p->setCurrentProgram (i); });
                sub.addSubMenu ("Preset interni", programs);
            }
            m.addSubMenu (title, sub);
        };
        if (t->instrument)
        {
            juce::PopupMenu sub;
            sub.addItem ("Rimuovi", [this, ti] { removePlugin (ti, -1); });
            entry ("Strumento: " + t->instrument->description.name, t->instrument->instance.get(), sub);
        }
        for (int i = 0; i < (int) t->effects.size(); ++i)
        {
            auto& slot = *t->effects[(size_t) i];
            juce::PopupMenu sub;
            sub.addItem ("Bypass", true, slot.bypass, [this, ti, i]
            {
                const juce::ScopedLock sl (session.engine.lock);
                auto& tr = *session.engine.tracks[(size_t) ti];
                if (i < (int) tr.effects.size()) tr.effects[(size_t) i]->bypass = ! tr.effects[(size_t) i]->bypass;
            });
            sub.addItem ("Rimuovi", [this, ti, i] { removePlugin (ti, i); });
            entry ("FX: " + slot.description.name, slot.instance.get(), sub);
        }
        m.showMenuAsync (juce::PopupMenu::Options());
    }

    void removePlugin (int ti, int fx)   // fx = -1: strumento
    {
        auto& e = session.engine;
        if (! juce::isPositiveAndBelow (ti, (int) e.tracks.size())) return;
        auto& tr = *e.tracks[(size_t) ti];
        std::unique_ptr<PluginSlot> dead;
        if (fx < 0)
        {
            if (! tr.instrument) return;
            closeWindows (tr.instrument->instance.get());
            const juce::ScopedLock sl (e.lock); dead = std::move (tr.instrument);
        }
        else if (fx < (int) tr.effects.size())
        {
            closeWindows (tr.effects[(size_t) fx]->instance.get());
            const juce::ScopedLock sl (e.lock);
            dead = std::move (tr.effects[(size_t) fx]); tr.effects.erase (tr.effects.begin() + fx);
        }
    }

    // ---------------- annulla / quantizza
    using Snapshot = std::map<Track*, std::vector<Clip>>;
    Snapshot snapshot() { Snapshot s; for (auto& t : session.engine.tracks) s[t.get()] = t->clips; return s; }
    void pushUndo()
    {
        undoStack.push_back (snapshot());
        if (undoStack.size() > 100) undoStack.erase (undoStack.begin());
        redoStack.clear();
    }
    void undo (bool redo)
    {
        auto& from = redo ? redoStack : undoStack;
        auto& to = redo ? undoStack : redoStack;
        if (from.empty() || session.engine.recording) return;
        to.push_back (snapshot());
        const juce::ScopedLock sl (session.engine.lock);
        for (auto& t : session.engine.tracks)
            if (auto it = from.back().find (t.get()); it != from.back().end()) t->clips = it->second;
        from.pop_back();
        session.selectedClip = -1;
        session.engine.panic();
    }
    void quantize()
    {
        auto* c = session.clip();
        if (c == nullptr) { log ("Quantizza: seleziona prima una clip."); return; }
        pushUndo();
        const juce::ScopedLock sl (session.engine.lock);
        for (auto& n : c->notes) n.start = std::round (n.start / piano.grid) * piano.grid;
    }

    // ---------------- progetto
    void newProject()
    {
        clearProject();
        session.engine.addTrack (false)->arm = false;
        session.engine.addTrack (false);
        session.engine.addTrack (true);
        projectFile = juce::File();
        selectTrack (0);
        refresh();
    }

    void clearProject()
    {
        auto& e = session.engine;
        e.finishRecording();
        e.playing = false; e.position = 0.0;
        windows.clear(); focused = nullptr;
        undoStack.clear(); redoStack.clear();
        while (! e.tracks.empty()) e.removeTrack (0);
        std::vector<std::unique_ptr<PluginSlot>> dead;
        { const juce::ScopedLock sl (e.lock); dead.swap (e.masterEffects); }
        session.selectedTrack = 0; session.selectedClip = -1;
    }

    static juce::XmlElement* slotXml (const PluginSlot& s, const juce::String& role)
    {
        auto* x = new juce::XmlElement ("SLOT");
        x->setAttribute ("role", role);
        x->setAttribute ("bypass", s.bypass);
        x->addChildElement (s.description.createXml().release());
        juce::MemoryBlock state;
        s.instance->getStateInformation (state);
        x->createNewChildElement ("STATE")->addTextElement (state.toBase64Encoding());
        return x;
    }

    bool writeProject (const juce::File& file)
    {
        auto& e = session.engine;
        juce::XmlElement x ("SOUNDFRANKONE");
        x.setAttribute ("bpm", (double) e.bpm);
        x.setAttribute ("master", (double) e.master);
        x.setAttribute ("loopStart", (double) e.loopStart);
        x.setAttribute ("loopEnd", (double) e.loopEnd);
        x.setAttribute ("loop", (bool) e.looping);
        for (auto& t : e.tracks)
        {
            auto* tx = x.createNewChildElement ("TRACK");
            tx->setAttribute ("name", t->name);  tx->setAttribute ("audio", t->isAudio);
            tx->setAttribute ("volume", t->volume); tx->setAttribute ("pan", t->pan);
            tx->setAttribute ("input", t->input); tx->setAttribute ("stereoInput", t->stereoInput);
            tx->setAttribute ("monitor", t->monitor); tx->setAttribute ("midiInput", t->midiInput);
            tx->setAttribute ("mute", t->mute);  tx->setAttribute ("solo", t->solo); tx->setAttribute ("arm", t->arm);
            if (t->instrument) tx->addChildElement (slotXml (*t->instrument, "instrument"));
            for (auto& f : t->effects) tx->addChildElement (slotXml (*f, "effect"));
            for (auto& c : t->clips)
            {
                auto* cx = tx->createNewChildElement ("CLIP");
                cx->setAttribute ("start", c.start); cx->setAttribute ("length", c.length);
                if (c.audio) cx->setAttribute ("file", c.audio->file.getFullPathName());
                for (auto& n : c.notes)
                {
                    auto* nx = cx->createNewChildElement ("N");
                    nx->setAttribute ("s", n.start); nx->setAttribute ("l", n.length); nx->setAttribute ("p", n.pitch);
                    nx->setAttribute ("v", n.velocity); nx->setAttribute ("c", n.channel);
                }
                for (auto& ev : c.events)
                {
                    auto* ex = cx->createNewChildElement ("E");
                    ex->setAttribute ("b", ev.beat);
                    ex->setAttribute ("d", juce::String::toHexString (ev.message.getRawData(), ev.message.getRawDataSize()));
                }
            }
        }
        for (auto& f : e.masterEffects) x.addChildElement (slotXml (*f, "master"));
        return x.writeTo (file);
    }

    bool readProject (const juce::File& file)
    {
        auto x = juce::parseXML (file);
        if (x == nullptr || ! x->hasTagName ("SOUNDFRANKONE")) { log ("Progetto non valido: " + file.getFileName()); return false; }
        clearProject();
        auto& e = session.engine;
        e.bpm = juce::jlimit (20.0, 300.0, x->getDoubleAttribute ("bpm", 120));
        e.master = (float) x->getDoubleAttribute ("master", 0.909);
        e.loopStart = x->getDoubleAttribute ("loopStart"); e.loopEnd = x->getDoubleAttribute ("loopEnd", 16);
        e.looping = x->getBoolAttribute ("loop");
        tempo.setValue (e.bpm, juce::dontSendNotification);
        auto slot = [this] (const juce::XmlElement& sx) -> std::unique_ptr<PluginSlot>
        {
            juce::PluginDescription d;
            auto* dx = sx.getChildByName ("PLUGIN");
            if (dx == nullptr || ! d.loadFromXml (*dx)) return nullptr;
            juce::String error;
            auto s = makeSlot (d, error);
            if (s == nullptr) { log ("Plugin mancante: " + d.name + " " + error); return nullptr; }
            juce::MemoryBlock state;
            if (auto* st = sx.getChildByName ("STATE"); st != nullptr && state.fromBase64Encoding (st->getAllSubText()))
                s->instance->setStateInformation (state.getData(), (int) state.getSize());
            s->bypass = sx.getBoolAttribute ("bypass");
            return s;
        };
        for (auto* tx : x->getChildIterator())
        {
            if (tx->hasTagName ("SLOT"))
            {
                if (auto s = slot (*tx)) { const juce::ScopedLock sl (e.lock); e.masterEffects.push_back (std::move (s)); }
                continue;
            }
            auto* t = e.addTrack (tx->getBoolAttribute ("audio"));
            t->name = tx->getStringAttribute ("name");
            t->input = tx->getIntAttribute ("input", 0); t->stereoInput = tx->getBoolAttribute ("stereoInput");
            t->monitor = tx->getBoolAttribute ("monitor"); t->midiInput = tx->getStringAttribute ("midiInput");
            t->volume = (float) tx->getDoubleAttribute ("volume", 0.7937); t->pan = (float) tx->getDoubleAttribute ("pan");
            t->mute = tx->getBoolAttribute ("mute"); t->solo = tx->getBoolAttribute ("solo"); t->arm = tx->getBoolAttribute ("arm");
            for (auto* cx : tx->getChildIterator())
            {
                if (cx->hasTagName ("SLOT"))
                {
                    auto s = slot (*cx);
                    if (s == nullptr) continue;
                    const juce::ScopedLock sl (e.lock);
                    if (cx->getStringAttribute ("role") == "instrument") t->instrument = std::move (s);
                    else t->effects.push_back (std::move (s));
                    continue;
                }
                Clip c;
                c.start = cx->getDoubleAttribute ("start"); c.length = cx->getDoubleAttribute ("length", 4);
                if (cx->hasAttribute ("file"))
                {
                    auto data = std::make_shared<AudioData>();
                    if (! loadAudio (juce::File (cx->getStringAttribute ("file")), *data))
                    { log ("File audio mancante: " + cx->getStringAttribute ("file")); continue; }
                    c.audio = data;
                }
                for (auto* nx : cx->getChildIterator())
                {
                    if (nx->hasTagName ("N"))
                        c.notes.push_back ({ nx->getDoubleAttribute ("s"), nx->getDoubleAttribute ("l"), juce::jlimit (0, 127, nx->getIntAttribute ("p")),
                                             (float) nx->getDoubleAttribute ("v"), juce::jlimit (1, 16, nx->getIntAttribute ("c", 1)) });
                    else
                    {
                        juce::MemoryBlock b; b.loadFromHexString (nx->getStringAttribute ("d"));
                        if (b.getSize() > 0) c.events.push_back ({ nx->getDoubleAttribute ("b"), juce::MidiMessage (b.getData(), (int) b.getSize()) });
                    }
                }
                const juce::ScopedLock sl (e.lock);
                t->clips.push_back (std::move (c));
            }
        }
        projectFile = file;
        selectTrack (0);
        refresh();
        return true;
    }

    void choose (const juce::String& title, const juce::String& pattern, bool saving, std::function<void (juce::File)> fn)
    {
        chooser = std::make_unique<juce::FileChooser> (title, juce::File::getSpecialLocation (juce::File::userDocumentsDirectory), pattern);
        const int flags = juce::FileBrowserComponent::canSelectFiles
                        | (saving ? juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting
                                  : juce::FileBrowserComponent::openMode);
        chooser->launchAsync (flags, [fn] (const juce::FileChooser& c) { if (c.getResult() != juce::File()) fn (c.getResult()); });
    }

    void save (bool as)
    {
        if (as || projectFile == juce::File())
            choose ("Salva progetto", "*.sf1", true, [this] (juce::File f) { projectFile = f.withFileExtension ("sf1"); save (false); });
        else log (writeProject (projectFile) ? "Salvato: " + projectFile.getFullPathName() : juce::String ("Salvataggio fallito!"));
    }

    void exportMix()
    {
        choose ("Esporta audio", "*.wav", true, [this] (juce::File f)
        {
            devices.removeAudioCallback (&session.engine);
            const bool ok = session.engine.exportWav (f.withFileExtension ("wav"));
            devices.addAudioCallback (&session.engine);
            log (ok ? "Esportato: " + f.getFileName() : juce::String ("Esportazione fallita (progetto vuoto?)"));
        });
    }

    void importFile()
    {
        chooser = std::make_unique<juce::FileChooser> ("Importa audio o MIDI (puoi sceglierne piu' di uno)",
                      juce::File::getSpecialLocation (juce::File::userMusicDirectory), "*.mid;*.midi;*.wav;*.aif;*.aiff;*.flac;*.ogg;*.mp3;*.wma");
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                                | juce::FileBrowserComponent::canSelectMultipleItems,
                              [this] (const juce::FileChooser& fc) { for (auto& f : fc.getResults()) addFile (f); });
    }

    void addFile (const juce::File& f)
    {
            auto& e = session.engine;
            pushUndo();
            if (f.hasFileExtension ("mid;midi"))
            {
                juce::FileInputStream in (f);
                juce::MidiFile mf;
                if (! in.openedOk() || ! mf.readFrom (in) || mf.getTimeFormat() <= 0) { log ("File MIDI non leggibile."); return; }
                const double ppq = mf.getTimeFormat();
                for (int i = 0; i < mf.getNumTracks(); ++i)
                {
                    juce::MidiMessageSequence seq (*mf.getTrack (i));
                    seq.updateMatchedPairs();
                    Clip c;
                    double end = 0;
                    for (auto* h : seq)
                    {
                        const auto& m = h->message;
                        const double beat = m.getTimeStamp() / ppq;
                        end = juce::jmax (end, beat);
                        if (m.isNoteOn())
                            c.notes.push_back ({ beat, h->noteOffObject ? h->noteOffObject->message.getTimeStamp() / ppq - beat : 0.25,
                                                 m.getNoteNumber(), m.getFloatVelocity(), m.getChannel() });
                        else if (! m.isNoteOff() && ! m.isMetaEvent() && ! m.isSysEx())
                            c.events.push_back ({ beat, m });
                    }
                    if (c.notes.empty()) continue;
                    c.length = std::ceil (end / 4.0 + 0.001) * 4.0;
                    auto* t = e.addTrack (false);
                    t->name = f.getFileNameWithoutExtension() + " " + juce::String (i + 1);
                    const juce::ScopedLock sl (e.lock);
                    t->clips.push_back (std::move (c));
                }
            }
            else
            {
                auto data = std::make_shared<AudioData>();
                if (! loadAudio (f, *data)) { log ("File audio non leggibile."); return; }
                auto* t = e.addTrack (true);
                t->name = f.getFileNameWithoutExtension();
                Clip c; c.length = data->buffer.getNumSamples() / data->sampleRate * e.bpm / 60.0; c.audio = data;
                const juce::ScopedLock sl (e.lock);
                t->clips.push_back (std::move (c));
            }
            refresh();
    }

    void deleteSelection (bool wholeTrack)
    {
        auto& e = session.engine;
        if (! wholeTrack)
        {
            if (session.clip() == nullptr) return;
            pushUndo();
            const juce::ScopedLock sl (e.lock);
            auto& v = session.track()->clips;
            v.erase (v.begin() + session.selectedClip);
        }
        else if (auto* t = session.track())
        {
            if (t->instrument) closeWindows (t->instrument->instance.get());
            for (auto& f : t->effects) closeWindows (f->instance.get());
            undoStack.clear(); redoStack.clear();
            e.removeTrack (session.selectedTrack);
            session.selectedTrack = juce::jmax (0, juce::jmin (session.selectedTrack, (int) e.tracks.size() - 1));
            controller.selectedTrack = session.selectedTrack;
        }
        session.selectedClip = -1;
        e.panic();
        refresh();
    }

    // ---------------- menu
    juce::StringArray getMenuBarNames() override { return { "File", "Modifica", "Traccia", "MIDI e controller", "Opzioni" }; }

    juce::PopupMenu getMenuForIndex (int i, const juce::String&) override
    {
        juce::PopupMenu m;
        auto item = [&m] (const juce::String& t, std::function<void()> f) { m.addItem (t, std::move (f)); };
        if (i == 0)
        {
            item ("Nuovo", [this] { newProject(); });
            item ("Apri...", [this] { choose ("Apri progetto", "*.sf1", false, [this] (juce::File f) { readProject (f); }); });
            item ("Salva  (Ctrl+S)", [this] { save (false); });
            item ("Salva con nome...", [this] { save (true); });
            m.addSeparator();
            item ("Importa MIDI / audio...", [this] { importFile(); });
            item ("Esporta mix in WAV...", [this] { exportMix(); });
            m.addSeparator();
            item ("Esci", [] { juce::JUCEApplication::getInstance()->systemRequestedQuit(); });
        }
        else if (i == 1)
        {
            item ("Annulla  (Ctrl+Z)", [this] { perform (Act::Undo, 0, 1, 0); });
            item ("Ripeti  (Ctrl+Y)", [this] { perform (Act::Redo, 0, 1, 0); });
            item ("Quantizza clip  (Q)", [this] { perform (Act::Quantize, 0, 1, 0); });
            item ("Elimina clip  (Canc)", [this] { deleteSelection (false); });
        }
        else if (i == 2)
        {
            item ("Nuova traccia MIDI / strumento", [this] { session.engine.addTrack (false); selectTrack ((int) session.engine.tracks.size() - 1); });
            item ("Nuova traccia audio", [this] { session.engine.addTrack (true); selectTrack ((int) session.engine.tracks.size() - 1); });
            item ("Elimina traccia", [this] { deleteSelection (true); });
        }
        else if (i == 3)
        {
            juce::PopupMenu learn;
            for (int a = 0; a < Act::NumTypes; ++a)
            {
                if (! Act::isPerStrip (a))
                {
                    learn.addItem (Act::name (a), [this, a] { startLearn (a, 0); });
                    continue;
                }
                juce::PopupMenu sub;
                for (int s = 0; s < 8; ++s) sub.addItem (juce::String (s + 1), [this, a, s] { startLearn (a, s); });
                learn.addSubMenu (Act::name (a), sub);
            }
            m.addItem ("Modalita' MiniLab 3 (per Analog Lab)", true, controller.miniLab, [this] { setMiniLab (! controller.miniLab); });
            item ("Configurazione guidata MiniLab 3 (tastiera in Preset)", [this] { startMiniGuide(); });
            item ("Configurazione guidata tastiera", [this] { startGuide(); });
            item ("Configurazione standard (cancella le assegnazioni)", [this] { endGuide(); controller.clearBindings(); });
            m.addSeparator();
            m.addSubMenu ("MIDI Learn", learn);
            item ("Annulla apprendimento", [this] { controller.cancelLearn(); });
            item ("Cancella tutte le assegnazioni", [this] { controller.clearBindings(); });
            item ("Ricollega dispositivi MIDI", [this] { controller.closeAll(); controller.refreshDevices(); });
        }
        else
        {
            item ("Audio e MIDI...", [this] { showAudioSettings(); });
            item ("Plugin: scansiona i VST3 adesso", [this] { autoScan.reset(); startAutoScan(); });
            item ("Plugin: cerca e gestisci...", [this] { scanPlugins(); });
        }
        return m;
    }
    void menuItemSelected (int, int) override {}

    void startLearn (int action, int strip)
    {
        controller.learn ((Act::Type) action, strip);
        log (juce::String ("MIDI Learn: muovi o premi il controllo da assegnare a \"") + Act::name (action) + "\""
             + (Act::isPerStrip (action) && action != Act::Master ? " " + juce::String (strip + 1) : juce::String()));
        tabs.setCurrentTabIndex (2);
    }

    bool keyPressed (const juce::KeyPress& k) override
    {
        const bool cmd = k.getModifiers().isCommandDown();
        const int c = k.getKeyCode();
        if (k == juce::KeyPress::spaceKey)                     perform (session.engine.playing ? Act::Stop : Act::Play, 0, 1, 0);
        else if (cmd && c == 'S')                              save (false);
        else if (cmd && c == 'Z')                              perform (Act::Undo, 0, 1, 0);
        else if (cmd && c == 'Y')                              perform (Act::Redo, 0, 1, 0);
        else if (c == 'R')                                     perform (Act::Record, 0, 1, 0);
        else if (c == 'L')                                     perform (Act::Loop, 0, 1, 0);
        else if (c == 'Q')                                     perform (Act::Quantize, 0, 1, 0);
        else if (k == juce::KeyPress::deleteKey || k == juce::KeyPress::backspaceKey) deleteSelection (false);
        else return false;
        return true;
    }

    void paint (juce::Graphics& g) override { g.fillAll (ui::panel); }

    void resized() override
    {
        auto r = getLocalBounds();
        menu.setBounds (r.removeFromTop (24));
        auto bar = r.removeFromTop (40).reduced (6, 5);
        auto put = [&bar] (juce::Component& c, int w) { c.setBounds (bar.removeFromLeft (w)); bar.removeFromLeft (4); };
        put (bRew, 90); put (bStop, 70); put (bPlay, 70); put (bRec, 90); put (bFwd, 90);
        put (bLoop, 60); put (bClick, 100); put (tempo, 160); put (clock, 130);
        bar = r.removeFromTop (40).reduced (6, 5);
        put (bAddAudio, 140); put (bAddMidi, 130); put (bImport, 180); bar.removeFromLeft (30);
        put (bInstr, 120); put (bFx, 90); put (bOpen, 130); bar.removeFromLeft (30); put (bMini, 170); put (bQuiet, 130);
        auto foot = r.removeFromBottom (controller.guided ? 34 : 22);
        if (controller.guided) { bEnd.setBounds (foot.removeFromRight (90).reduced (3)); bSkip.setBounds (foot.removeFromRight (90).reduced (3)); }
        status.setBounds (foot);
        tabs.setBounds (r.removeFromBottom (juce::jmax (310, r.getHeight() * 2 / 5)));
        arrange.setBounds (r);
        resizeMixer();
    }
    void resizeMixer()
    {
        mixer.setSize (juce::jmax (mixerView.getWidth(), ((int) session.engine.tracks.size() + 1) * 124),
                       juce::jmax (0, mixerView.getHeight() - mixerView.getScrollBarThickness()));
    }

private:
    juce::PropertiesFile& settings() { return *props.getUserSettings(); }
    void saveSettings()
    {
        if (auto x = known.createXml()) settings().setValue ("plugins", x.get());
        if (auto x = devices.createStateXml()) settings().setValue ("audio", x.get());
        auto b = controller.saveBindings();
        settings().setValue ("bindings", b.get());
        props.saveIfNeeded();
    }

    void log (const juce::String& s)
    {
        logLines.add (s);
        while (logLines.size() > 300) logLines.remove (0);
        logDirty = true;
        if (! s.contains ("  |  ")) { status.setText (s, juce::dontSendNotification); statusHold = 120; }
    }

    void timerCallback() override
    {
        auto& e = session.engine;
        const double p = e.position;
        clock.setText (juce::String ((int) (p / 4) + 1) + " : " + juce::String ((int) p % 4 + 1) + " : "
                         + juce::String ((int) (p * 4) % 4 + 1), juce::dontSendNotification);
        bPlay.setColour (juce::TextButton::buttonColourId, e.playing ? ui::clip : ui::line);
        bRec.setColour (juce::TextButton::buttonColourId, e.recording ? ui::rec : ui::line);
        bLoop.setColour (juce::TextButton::buttonColourId, e.looping ? ui::accent : ui::line);
        bClick.setColour (juce::TextButton::buttonColourId, e.metronome ? ui::accent : ui::line);
        bMini.setColour (juce::TextButton::buttonColourId, controller.miniLab ? ui::accent : ui::line);
        if (e.playing && arrange.xOf (p) > arrange.getWidth() - 40) arrange.first = std::floor (p / 4) * 4;
        if (e.playing && p < arrange.first) arrange.first = std::floor (p / 4) * 4;
        arrange.repaint();
        mixer.refresh();
        if (logDirty) { logDirty = false; monitorBox.setText (logLines.joinIntoString ("\n")); monitorBox.moveCaretToEnd(); }
        if (controller.guided && ! controller.isLearning()) nextStep();
        if (autoScan != nullptr && ! autoScan->isThreadRunning())
        {
            autoScan.reset();
            saveSettings();
            log ("Scansione finita: " + juce::String (known.getNumTypes()) + " plugin trovati.");
        }
        if (controller.guided) status.setText (guideText, juce::dontSendNotification);
        else if (autoScan != nullptr) status.setText ("Cerco i plugin: " + autoScan->getCurrent(), juce::dontSendNotification);
        else if (statusHold > 0) --statusHold;
        else
        {
            const char* modes[] = { "Pan", "Volume", "Plugin", "Send/Plugin pag. 2" };
            const auto names = controller.connectedNames();
            status.setText ("MIDI: " + (names.isEmpty() ? juce::String ("nessun dispositivo") : names.joinIntoString (", "))
                              + "    |    Manopole: " + (controller.miniLab ? "MiniLab 3" : modes[(int) controller.knobMode.load()])
                              + "    |    Banco " + juce::String (controller.bank + 1)
                              + "    |    Carico audio " + juce::String (juce::roundToInt (devices.getCpuUsage() * 100)) + "%", juce::dontSendNotification);
        }
        controller.updateLeds();
        if (++saveTicks > 900) { saveTicks = 0; saveSettings(); }
    }

    struct ScreenKeys : public juce::MidiKeyboardState::Listener
    {
        explicit ScreenKeys (Controller& c) : ctl (c) {}
        void handleNoteOn (juce::MidiKeyboardState*, int ch, int n, float v) override { ctl.handle ("tastiera a schermo", juce::MidiMessage::noteOn (ch, n, v)); }
        void handleNoteOff (juce::MidiKeyboardState*, int ch, int n, float) override  { ctl.handle ("tastiera a schermo", juce::MidiMessage::noteOff (ch, n)); }
        Controller& ctl;
    };

public:
    // usati anche dal collaudo automatico
    Session session;
    Controller controller { session.engine, *this };
    juce::AudioPluginFormatManager formats;
    juce::KnownPluginList known;
    juce::OwnedArray<PluginWindow> windows;

private:
    juce::ApplicationProperties props;
    juce::AudioDeviceManager devices;
    juce::MidiDeviceListConnection midiList;
    juce::AudioPluginInstance* focused = nullptr;
    juce::File projectFile;
    std::vector<Snapshot> undoStack, redoStack;
    std::unique_ptr<juce::FileChooser> chooser;

    juce::MenuBarComponent menu;
    juce::TextButton bRew { "<< Indietro" }, bStop { "Stop" }, bPlay { "Play" }, bRec { "Registra" }, bFwd { "Avanti >>" }, bLoop { "Loop" },
                     bClick { "Metronomo" }, bInstr { "+ Strumento" }, bFx { "+ FX" }, bOpen { "VST e preset" };
    juce::Slider tempo;
    juce::TextButton bAddAudio { "+ Traccia audio" }, bAddMidi { "+ Traccia MIDI" }, bImport { "Importa audio / MIDI" }, bQuiet { "Stop fischio" }, bMini { "Modalita' MiniLab 3" };
    juce::TextButton bSkip { "Salta" }, bEnd { "Fine" };
    std::unique_ptr<AutoScan> autoScan;
    std::vector<std::pair<Act::Type, int>> steps;
    int step = 0;
    juce::String guideText;
    juce::Label clock, status;
    Arrange arrange { session };
    PianoRoll piano { session };
    Mixer mixer { session };
    juce::Viewport mixerView;
    juce::TextEditor monitorBox;
    juce::MidiKeyboardState keyboardState;
    juce::MidiKeyboardComponent keyboard { keyboardState, juce::MidiKeyboardComponent::horizontalKeyboard };
    ScreenKeys screenKeys { controller };
    juce::TabbedComponent tabs { juce::TabbedButtonBar::TabsAtTop };
    juce::StringArray logLines;
    bool logDirty = false;
    int statusHold = 0, saveTicks = 0;
};

#include "SelfTest.h"

class App : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override    { return "Sound Frank One"; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    bool moreThanOneInstanceAllowed() override          { return true; }   // serve per la scansione plugin

    void initialise (const juce::String&) override
    {
        const auto args = getCommandLineParameterArray();
        if (args.size() == 4 && args[0] == "--scan") { scanChild (args); quit(); return; }
        juce::LookAndFeel::getDefaultLookAndFeel().setColour (juce::ResizableWindow::backgroundColourId, ui::panel);
        if (args.size() == 2 && args[0] == "--selftest")
        {
            setApplicationReturnValue (runSelfTest (juce::File (args[1])));
            quit(); return;
        }
        window = std::make_unique<Window>();
        if (window->view->known.getNumTypes() == 0) window->view->startAutoScan();
        if (args.size() == 1 && juce::File::isAbsolutePath (args[0])) window->view->readProject (juce::File (args[0]));
    }
    void shutdown() override { window.reset(); }

private:
    struct Window : public juce::DocumentWindow
    {
        Window() : DocumentWindow ("Sound Frank One", ui::panel, DocumentWindow::allButtons)
        {
            setUsingNativeTitleBar (true);
            view = new MainView();
            setContentOwned (view, true);
            setResizable (true, false);
            setResizeLimits (1000, 650, 10000, 10000);
            centreWithSize (getWidth(), getHeight());
            setVisible (true);
        }
        void closeButtonPressed() override { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }
        MainView* view;
    };
    std::unique_ptr<Window> window;
};

START_JUCE_APPLICATION (App)
