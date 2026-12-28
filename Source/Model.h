#pragma once
#include <juce_audio_utils/juce_audio_utils.h>

// ---------------------------------------------------------------- dati del progetto
struct Note { double start = 0, length = 1; int pitch = 60; float velocity = 0.8f; int channel = 1; };
struct Event { double beat = 0; juce::MidiMessage message; };

struct AudioData { juce::File file; juce::AudioBuffer<float> buffer; double sampleRate = 44100; std::vector<float> peaks; };
constexpr int peakStep = 256;               // campioni per ogni picco della forma d'onda

struct Clip
{
    double start = 0, length = 4;             // in quarti
    std::vector<Note> notes;                  // posizioni relative all'inizio della clip
    std::vector<Event> events;                // CC, pitch bend, aftertouch, program change
    std::shared_ptr<AudioData> audio;         // solo tracce audio
};

struct PluginSlot
{
    std::unique_ptr<juce::AudioPluginInstance> instance;
    juce::PluginDescription description;
    bool bypass = false;
    juce::AudioBuffer<float> scratch;         // riusato a ogni blocco
};

// Suono interno: le tracce MIDI senza plugin suonano comunque
struct SimpleSynth
{
    struct Voice { int note = -1; double phase = 0; float gain = 0, env = 0; bool held = false, sustained = false; unsigned age = 0; };
    std::array<Voice, 16> voices;
    bool pedal = false;
    unsigned counter = 0;

    void handle (const juce::MidiMessage& m)
    {
        if (m.isNoteOn())
        {
            auto* v = &voices[0];
            for (auto& x : voices) { if (x.note < 0) { v = &x; break; } if (x.age < v->age) v = &x; }
            *v = { m.getNoteNumber(), 0.0, m.getFloatVelocity() * 0.22f, 0.0f, true, false, ++counter };
        }
        else if (m.isNoteOff()) { for (auto& v : voices) if (v.note == m.getNoteNumber() && v.held) { v.held = false; v.sustained = pedal; } }
        else if (m.isSustainPedalOn()) pedal = true;
        else if (m.isSustainPedalOff() || m.isAllNotesOff() || m.isAllSoundOff())
        {
            pedal = false;
            for (auto& v : voices) { v.sustained = false; if (! m.isSustainPedalOff()) v.held = false; }
        }
    }

    void render (juce::AudioBuffer<float>& out, const juce::MidiBuffer& midi, double rate)
    {
        const int n = out.getNumSamples();
        int pos = 0;
        auto it = midi.begin();
        while (pos < n)
        {
            while (it != midi.end() && (*it).samplePosition <= pos) { handle ((*it).getMessage()); ++it; }
            const int end = it != midi.end() ? juce::jmin (n, (*it).samplePosition) : n;
            for (auto& v : voices)
            {
                if (v.note < 0) continue;
                const double step = juce::MidiMessage::getMidiNoteInHertz (v.note) / rate;
                for (int i = pos; i < end; ++i)
                {
                    const bool on = v.held || v.sustained;
                    v.env += ((on ? 1.0f : 0.0f) - v.env) * (on ? 0.01f : 0.002f);
                    const float a = (float) (v.phase * juce::MathConstants<double>::twoPi);
                    const float s = (std::sin (a) + 0.3f * std::sin (2 * a) + 0.12f * std::sin (3 * a)) * v.env * v.gain;
                    out.addSample (0, i, s); out.addSample (1, i, s);
                    v.phase += step; v.phase -= std::floor (v.phase);
                    if (! on && v.env < 0.001f) { v.note = -1; break; }
                }
            }
            pos = end;
        }
    }
};

struct Track
{
    juce::String name;
    bool isAudio = false;
    float volume = 0.7937f;                   // posizione del fader 0..1
    float pan = 0.0f;                         // -1..1
    bool mute = false, solo = false, arm = false;
    float level = 0.0f;                       // meter
    int input = 0;                            // primo canale d'ingresso (audio), -1 = nessuno
    bool stereoInput = false, monitor = false;
    float inputLevel = 0.0f;
    juce::String midiInput;                   // vuoto = tutti i dispositivi
    std::vector<Clip> clips;
    std::unique_ptr<PluginSlot> instrument;
    SimpleSynth synth;
    juce::AudioBuffer<float> mixBuffer, playedBuffer;
    juce::MidiBuffer midiBuffer, liveBuffer, pluginMidi;
    std::vector<std::unique_ptr<PluginSlot>> effects;
    juce::MidiMessageCollector live;          // MIDI dal vivo verso questa traccia
    std::vector<std::pair<int, int>> sounding; // note della sequenza attive (canale, nota)
};

// fader 0..1  ->  -60..+6 dB (0 = muto)
inline float faderToDb (float p)   { return p <= 0.0f ? -100.0f : p * 66.0f - 60.0f; }
inline float faderToGain (float p) { return juce::Decibels::decibelsToGain (faderToDb (p), -99.0f); }

inline bool loadAudio (const juce::File& f, AudioData& d)
{
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
    if (r == nullptr || r->lengthInSamples <= 0 || r->lengthInSamples > (juce::int64) (r->sampleRate * 3600)) return false;
    d.file = f; d.sampleRate = r->sampleRate;
    d.buffer.setSize (2, (int) r->lengthInSamples);
    r->read (&d.buffer, 0, (int) r->lengthInSamples, 0, true, true);
    d.peaks.clear();
    for (int i = 0; i < d.buffer.getNumSamples(); i += peakStep)
        d.peaks.push_back (d.buffer.getMagnitude (i, juce::jmin (peakStep, d.buffer.getNumSamples() - i)));
    return true;
}
