#pragma once
#include "Engine.h"

// ---------------------------------------------------------------- azioni comandabili
namespace Act
{
    enum Type { Play, Stop, Record, Loop, Rewind, Forward, Metronome, Undo, Redo, Save, Quantize, View,
                TrackPrev, TrackNext, BankPrev, BankNext, OpenPlugin, Panic, AddMarker,
                Master, Volume, Pan, Param, Arm, Solo, Mute, Select,
                MlKnob, MlFader, MlEncoder, MlClick, NumTypes };

    inline bool isContinuous (int t) { return t == Master || t == Volume || t == Pan || t == Param || t == MlKnob || t == MlFader || t == MlEncoder; }
    inline bool isPerStrip (int t)   { return t >= Volume && t != MlEncoder && t != MlClick; }
    inline const char* name (int t)
    {
        static const char* n[] = { "Play", "Stop", "Registra", "Loop", "Indietro", "Avanti", "Metronomo", "Annulla",
            "Ripeti", "Salva", "Quantizza", "Cambia vista", "Traccia precedente", "Traccia successiva",
            "Banco precedente", "Banco successivo", "Apri plugin", "Panico MIDI", "Marcatore", "Volume master",
            "Volume", "Pan", "Parametro plugin", "Arma", "Solo", "Muto", "Seleziona",
            "MiniLab manopola", "MiniLab fader", "MiniLab encoder", "MiniLab click encoder" };
        return n[t];
    }
}

// Cio' che il controller chiede all'applicazione (implementato dalla finestra principale)
struct HostActions
{
    virtual ~HostActions() = default;
    // value: 0..1 assoluto; delta: passi relativi (se diverso da 0 ha la precedenza)
    virtual void perform (Act::Type, int strip, float value, int delta) = 0;
    virtual void monitor (const juce::String& line) = 0;
};

enum class KnobMode { Pan, Volume, Device, Sends };

// ---------------------------------------------------------------- MIDI, Mackie Control e MIDI Learn
class Controller : public juce::MidiInputCallback
{
public:
    Controller (Engine& e, HostActions& h) : engine (e), host (h) {}
    ~Controller() override { closeAll(); masterReference.clear(); }

    std::atomic<int> selectedTrack { 0 }, bank { 0 };
    std::atomic<KnobMode> knobMode { KnobMode::Pan };
    std::atomic<int> paramPage { 0 };
    std::atomic<bool> miniLab { false };      // la Oxygen si comporta come una MiniLab 3

    // Messaggi di fabbrica della MiniLab 3 (modalita' Arturia)
    void miniLabControl (Act::Type a, int strip, float value, int delta)
    {
        static const int knobCc[8] = { 74, 71, 76, 77, 93, 18, 19, 16 }, faderCc[4] = { 82, 83, 85, 17 };
        const juce::String port = "tastiera a schermo";
        auto cc = [&] (int number, int v) { toTracks (port, juce::MidiMessage::controllerEvent (1, number, juce::jlimit (0, 127, v))); };
        if (a == Act::MlKnob && strip >= 0 && strip < 8)
        {
            auto& v = knobValue[(size_t) strip];
            v = juce::jlimit (0, 127, delta != 0 ? v + delta * 2 : juce::roundToInt (value * 127.0f));
            cc (knobCc[strip], v);
        }
        else if (a == Act::MlFader && strip >= 0 && strip < 4) cc (faderCc[strip], juce::roundToInt (value * 127.0f));
        else if (a == Act::MlEncoder)
        {
            const int step = delta != 0 ? delta : (value > 0.5f ? 1 : -1);
            cc (114, 64 + juce::jlimit (-10, 10, step));
        }
        else if (a == Act::MlClick) { cc (115, 127); cc (115, 0); }
    }

    // consegna un messaggio alle tracce che suonano (selezionata o armata)
    void toTracks (const juce::String& port, const juce::MidiMessage& m)
    {
        const juce::ScopedLock sl (engine.lock);
        const int sel = selectedTrack;
        for (int i = 0; i < (int) engine.tracks.size(); ++i)
        {
            auto& t = *engine.tracks[(size_t) i];
            if ((t.isAudio && ! t.instrument) || ! (i == sel || t.arm)) continue;
            if (t.midiInput.isNotEmpty() && t.midiInput != port && port != "tastiera a schermo") continue;
            auto copy = m;
            copy.setTimeStamp (juce::Time::getMillisecondCounterHiRes() * 0.001);
            t.live.addMessageToQueue (copy);
        }
    }

    // Porta riservata al controllo DAW: Windows "MIDIIN3 (Oxygen Pro 49)", macOS "... Mackie/HUI"
    static bool isControlPort (const juce::String& name)
    {
        const auto n = name.toLowerCase();
        if (n.contains ("mackie")) return true;
        return n.contains ("oxygen pro") && (n.startsWith ("midiin3") || n.startsWith ("midiout3")
                 || n.endsWith (" midi 3") || n.endsWith (":2") || n.contains ("port 3"));
    }

    // ---- dispositivi (chiamata anche quando si collega o scollega qualcosa)
    void refreshDevices()
    {
        const auto ins = juce::MidiInput::getAvailableDevices();
        for (auto it = inputs.begin(); it != inputs.end();)
        {
            bool there = false;
            for (auto& d : ins) there = there || d.identifier == it->first;
            if (there) { ++it; continue; }
            host.monitor ("Scollegato: " + it->second->getName());
            it->second->stop();
            it = inputs.erase (it);
            engine.panic();
        }
        for (auto& d : ins)
        {
            if (inputs.count (d.identifier) != 0) continue;
            if (auto in = juce::MidiInput::openDevice (d.identifier, this))
            {
                in->start();
                inputs[d.identifier] = std::move (in);
                host.monitor ("Collegato: " + d.name + (isControlPort (d.name) ? "  [superficie di controllo]" : ""));
            }
            else host.monitor ("Impossibile aprire " + d.name + " (usato da un altro programma?)");
        }
        std::unique_ptr<juce::MidiOutput> out;
        for (auto& d : juce::MidiOutput::getAvailableDevices())
            if (isControlPort (d.name)) { out = juce::MidiOutput::openDevice (d.identifier); break; }
        {
            const juce::ScopedLock sl (outLock);
            feedback = std::move (out);
            ledState.fill (-1);
        }
    }

    void closeAll()
    {
        for (auto& i : inputs) i.second->stop();
        inputs.clear();
        const juce::ScopedLock sl (outLock);
        feedback.reset();
    }

    juce::StringArray connectedNames() const
    {
        juce::StringArray a;
        for (auto& i : inputs) a.add (i.second->getName());
        return a;
    }

    void handleIncomingMidiMessage (juce::MidiInput* source, const juce::MidiMessage& m) override
    {
        handle (source != nullptr ? source->getName() : juce::String ("tastiera a schermo"), m);
    }

    // punto unico di ingresso (usato anche dal collaudo)
    void handle (const juce::String& port, const juce::MidiMessage& m)
    {
        if (m.isActiveSense() || m.isMidiClock()) return;
        const bool control = isControlPort (port);
        report (port, m);
        if (learning (port, m) || learned (port, m)) return;
        if (control) { mackie (m); return; }

        // MIDI Machine Control (tasti trasporto in alcune modalita')
        if (m.isMidiMachineControlMessage())
        {
            switch (m.getMidiMachineControlCommand())
            {
                case juce::MidiMessage::mmc_play:          post (Act::Play); break;
                case juce::MidiMessage::mmc_stop:          post (Act::Stop); break;
                case juce::MidiMessage::mmc_recordStart:   post (Act::Record); break;
                case juce::MidiMessage::mmc_fastforward:   post (Act::Forward); break;
                case juce::MidiMessage::mmc_rewind:        post (Act::Rewind); break;
                default: break;
            }
            return;
        }
        if (m.isMidiStart() || m.isMidiContinue()) { post (Act::Play); return; }
        if (m.isMidiStop()) { post (Act::Stop); return; }
        if (m.isSysEx()) return;

        // tutto il resto (note, pad, CC, pitch bend, aftertouch) va allo strumento della traccia
        toTracks (port, m);
    }

    // ---- MIDI Learn
    struct Binding { juce::String port; int status, data1, action, strip; bool relative; };
    std::vector<Binding> bindings;
    juce::CriticalSection bindingLock;

    void learn (Act::Type a, int strip)
    {
        const juce::ScopedLock sl (bindingLock);
        pending = a; pendingStrip = strip;
    }
    std::atomic<bool> guided { false };     // configurazione guidata in corso
    bool isLearning() const { return pending >= 0; }
    void cancelLearn() { pending = -1; }
    void clearBindings() { const juce::ScopedLock sl (bindingLock); bindings.clear(); }

    std::unique_ptr<juce::XmlElement> saveBindings()
    {
        const juce::ScopedLock sl (bindingLock);
        auto x = std::make_unique<juce::XmlElement> ("BINDINGS");
        for (auto& b : bindings)
        {
            auto* e = x->createNewChildElement ("B");
            e->setAttribute ("port", b.port);       e->setAttribute ("status", b.status);
            e->setAttribute ("data1", b.data1);     e->setAttribute ("action", b.action);
            e->setAttribute ("strip", b.strip);     e->setAttribute ("relative", b.relative);
        }
        return x;
    }
    void loadBindings (const juce::XmlElement& x)
    {
        const juce::ScopedLock sl (bindingLock);
        bindings.clear();
        for (auto* e : x.getChildIterator())
        {
            const int a = e->getIntAttribute ("action", -1);
            if (a >= 0 && a < Act::NumTypes)
                bindings.push_back ({ e->getStringAttribute ("port"), e->getIntAttribute ("status"), e->getIntAttribute ("data1"),
                                      a, e->getIntAttribute ("strip"), e->getBoolAttribute ("relative") });
        }
    }

    // ---- LED della tastiera (chiamata dal timer dell'interfaccia)
    void updateLeds()
    {
        std::array<int, 128> want; want.fill (-1);
        {
            const juce::ScopedLock sl (engine.lock);
            for (int i = 0; i < 8; ++i)
            {
                const int k = bank * 8 + i;
                const bool ok = k < (int) engine.tracks.size();
                auto* t = ok ? engine.tracks[(size_t) k].get() : nullptr;
                want[(size_t) i]        = ok && t->arm ? 127 : 0;
                want[(size_t) (8 + i)]  = ok && t->solo ? 127 : 0;
                want[(size_t) (16 + i)] = ok && t->mute ? 127 : 0;
                want[(size_t) (24 + i)] = ok && k == selectedTrack ? 127 : 0;
            }
        }
        want[86] = engine.looping ? 127 : 0;   want[89] = engine.metronome ? 127 : 0;
        want[93] = engine.playing ? 0 : 127;   want[94] = engine.playing ? 127 : 0;
        want[95] = engine.recording ? 127 : 0;
        const juce::ScopedLock sl (outLock);
        if (feedback == nullptr) return;
        for (int n = 0; n < 128; ++n)
            if (want[(size_t) n] >= 0 && want[(size_t) n] != ledState[(size_t) n])
            {
                ledState[(size_t) n] = want[(size_t) n];
                feedback->sendMessageNow (juce::MidiMessage (0x90, n, want[(size_t) n]));
            }
    }

private:
    Engine& engine;
    HostActions& host;
    std::map<juce::String, std::unique_ptr<juce::MidiInput>> inputs;
    std::unique_ptr<juce::MidiOutput> feedback;
    juce::CriticalSection outLock;
    std::array<int, 128> ledState {};
    std::array<int, 8> knobValue { 64, 64, 64, 64, 64, 64, 64, 64 };
    std::atomic<int> pending { -1 };
    int pendingStrip = 0;
    juce::WeakReference<Controller>::Master masterReference;
    friend class juce::WeakReference<Controller>;

    void post (Act::Type a, int strip = 0, float value = 1.0f, int delta = 0)
    {
        juce::WeakReference<Controller> self (this);
        auto run = [self, a, strip, value, delta] { if (self != nullptr) self->host.perform (a, strip, value, delta); };
        if (juce::MessageManager::getInstance()->isThisTheMessageThread()) run();
        else juce::MessageManager::callAsync (run);
    }

    void report (const juce::String& port, const juce::MidiMessage& m)
    {
        auto line = port + "  |  " + juce::String::toHexString (m.getRawData(), juce::jmin (12, m.getRawDataSize()))
                    + "  |  " + m.getDescription();
        juce::WeakReference<Controller> self (this);
        if (juce::MessageManager::getInstance()->isThisTheMessageThread()) host.monitor (line);
        else juce::MessageManager::callAsync ([self, line] { if (self != nullptr) self->host.monitor (line); });
    }

    static int statusKey (const juce::MidiMessage& m)
    {
        const int s = m.getRawData()[0];
        return (s & 0xf0) == 0x80 ? (s | 0x10) : s;       // note-off come note-on
    }

    bool learning (const juce::String& port, const juce::MidiMessage& m)
    {
        if (pending < 0 || m.getRawDataSize() < 2 || m.getRawData()[0] >= 0xf0 || m.isNoteOff()) return false;
        const juce::ScopedLock sl (bindingLock);
        const int status = statusKey (m), d1 = m.isPitchWheel() ? 0 : m.getRawData()[1];
        const bool relative = m.isController() && Act::isContinuous (pending) && isControlPort (port);   // i V-Pot Mackie sono relativi
        if (guided)   // un controllo gia' assegnato non deve occupare anche il passo successivo
            for (auto& b : bindings)
                if (b.port == port && b.status == status && b.data1 == d1) return true;
        bindings.erase (std::remove_if (bindings.begin(), bindings.end(), [&] (const Binding& b)
            { return b.port == port && b.status == status && b.data1 == d1; }), bindings.end());
        bindings.push_back ({ port, status, d1, pending, pendingStrip, relative });
        juce::WeakReference<Controller> self (this);
        const juce::String text = juce::String ("Appreso: ") + Act::name (pending);
        juce::MessageManager::callAsync ([self, text] { if (self != nullptr) self->host.monitor (text); });
        pending = -1;
        return true;
    }

    bool learned (const juce::String& port, const juce::MidiMessage& m)
    {
        if (m.getRawDataSize() < 2 || m.getRawData()[0] >= 0xf0) return false;
        const juce::ScopedLock sl (bindingLock);
        const int status = statusKey (m), d1 = m.isPitchWheel() ? 0 : m.getRawData()[1];
        for (auto& b : bindings)
        {
            if (b.port != port || b.status != status || b.data1 != d1) continue;
            const auto type = (Act::Type) b.action;
            if (Act::isContinuous (b.action))
            {
                if (m.isPitchWheel())        post (type, b.strip, m.getPitchWheelValue() / 16383.0f);
                else if (b.relative)         post (type, b.strip, 0, relativeDelta (m.getRawData()[2]));
                else if (m.getRawDataSize() > 2) post (type, b.strip, m.getRawData()[2] / 127.0f);
                else                         post (type, b.strip, m.getRawData()[1] / 127.0f);
            }
            else
            {
                const bool release = m.isNoteOff() || (m.isController() && m.getControllerValue() == 0);
                if (! release) post (type, b.strip);
            }
            return true;
        }
        return false;
    }

    // codifica relativa: 1..63 orario, 65..127 antiorario (bit 6 = segno)
    static int relativeDelta (int v) { return (v & 0x40) ? -(v & 0x3f) : (v & 0x3f); }

    void mackie (const juce::MidiMessage& m)
    {
        const int base = bank * 8;
        if (m.isPitchWheel())                              // 8 fader + master
        {
            const float v = m.getPitchWheelValue() / 16383.0f;
            if (miniLab && m.getChannel() <= 4) post (Act::MlFader, m.getChannel() - 1, v);
            else if (m.getChannel() <= 8) post (Act::Volume, base + m.getChannel() - 1, v);
            else if (m.getChannel() == 9) post (Act::Master, 0, v);
            return;
        }
        if (m.isController())
        {
            const int cc = m.getControllerNumber(), d = relativeDelta (m.getControllerValue());
            if (cc >= 16 && cc <= 23)                      // manopole (V-Pot)
            {
                const int i = cc - 16;
                if (miniLab) { post (Act::MlKnob, i, 0, d); return; }
                switch (knobMode.load())
                {
                    case KnobMode::Pan:    post (Act::Pan, base + i, 0, d); break;
                    case KnobMode::Volume: post (Act::Volume, base + i, 0, d); break;
                    case KnobMode::Device:
                    case KnobMode::Sends:  post (Act::Param, paramPage * 8 + i, 0, d); break;
                }
            }
            else if (cc == 60)                                               // jog wheel
            {
                if (miniLab) post (Act::MlEncoder, 0, 0, d);
                else post (d > 0 ? Act::Forward : Act::Rewind);
            }
            else if (cc == 123 || cc == 120) post (Act::Panic);
            return;
        }
        if (! m.isNoteOn()) return;
        const int n = m.getNoteNumber();
        if (miniLab && n >= 96 && n <= 99) { post (Act::MlEncoder, 0, 0, (n == 96 || n == 98) ? -1 : 1); return; }
        if (miniLab && n == 83) { post (Act::MlClick); return; }
        if (n < 8)        post (Act::Arm, base + n);
        else if (n < 16)  post (Act::Solo, base + n - 8);
        else if (n < 24)  post (Act::Mute, base + n - 16);
        else if (n < 32)  post (Act::Select, base + n - 24);
        else if (n < 40)  post (Act::Pan, base + n - 32, 0.5f);          // pressione manopola = pan al centro
        else switch (n)
        {
            case 40: knobMode = KnobMode::Volume; break;
            case 41: knobMode = KnobMode::Sends;  paramPage = 1; break;
            case 42: knobMode = KnobMode::Pan;    break;
            case 43: case 44: case 45: knobMode = KnobMode::Device; paramPage = 0; break;
            case 46: post (Act::BankPrev); break;
            case 47: post (Act::BankNext); break;
            case 48: case 98: post (Act::TrackPrev); break;
            case 49: case 99: post (Act::TrackNext); break;
            case 96: post (Act::TrackPrev); break;          // freccia su
            case 97: post (Act::TrackNext); break;          // freccia giu'
            case 50: case 100: post (Act::View); break;
            case 80: post (Act::Save); break;
            case 81: post (Act::Undo); break;
            case 79: post (Act::Redo); break;
            case 83: post (Act::OpenPlugin); break;         // Invio (encoder premuto)
            case 82: post (Act::View); break;
            case 84: post (Act::AddMarker); break;
            case 86: post (Act::Loop); break;
            case 89: post (Act::Metronome); break;
            case 91: post (Act::Rewind); break;
            case 92: post (Act::Forward); break;
            case 93: post (Act::Stop); break;
            case 94: post (Act::Play); break;
            case 95: post (Act::Record); break;
            default: break;
        }
    }

    JUCE_DECLARE_NON_COPYABLE (Controller)
};
