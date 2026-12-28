#pragma once
#include <juce_audio_utils/juce_audio_utils.h>

// ---------------------------------------------------------------- dati del progetto
struct Note { double start = 0, length = 1; int pitch = 60; float velocity = 0.8f; int channel = 1; };
struct Event { double beat = 0; juce::MidiMessage message; };

struct AudioData { juce::File file; juce::AudioBuffer<float> buffer; double sampleRate = 44100; };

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
};

struct Track
{
    juce::String name;
    bool isAudio = false;
    float volume = 0.7937f;                   // posizione del fader 0..1
    float pan = 0.0f;                         // -1..1
    bool mute = false, solo = false, arm = false;
    float level = 0.0f;                       // meter
    std::vector<Clip> clips;
    std::unique_ptr<PluginSlot> instrument;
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
    return true;
}
