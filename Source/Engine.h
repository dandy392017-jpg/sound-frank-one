#pragma once
#include "Model.h"

// ---------------------------------------------------------------- motore audio / sequencer
class Engine : public juce::AudioIODeviceCallback, private juce::AudioPlayHead
{
public:
    juce::CriticalSection lock;               // protegge tracks
    std::vector<std::unique_ptr<Track>> tracks;
    std::vector<std::unique_ptr<PluginSlot>> masterEffects;

    std::atomic<double> position { 0.0 };     // in quarti
    std::atomic<bool> playing { false }, recording { false }, looping { false }, metronome { false };
    std::atomic<double> bpm { 120.0 };
    std::atomic<double> loopStart { 0.0 }, loopEnd { 16.0 };
    std::atomic<float> master { 0.909f }, masterLevel { 0.0f };

    double sampleRate = 44100.0;
    int blockSize = 512;
    juce::File recordFolder = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory)
                                  .getChildFile ("Sound Frank One/Registrazioni");

    Engine() { writerThread.startThread(); }
    ~Engine() override { finishRecording(); writerThread.stopThread (2000); }

    Track* addTrack (bool audio)
    {
        auto t = std::make_unique<Track>();
        t->isAudio = audio;
        t->name = juce::String (audio ? "Audio " : "MIDI ") + juce::String ((int) tracks.size() + 1);
        t->live.reset (sampleRate);
        t->sounding.reserve (256);
        auto* p = t.get();
        const juce::ScopedLock sl (lock);
        tracks.push_back (std::move (t));
        return p;
    }

    void removeTrack (int i)
    {
        finishRecording();
        std::unique_ptr<Track> dead;
        const juce::ScopedLock sl (lock);
        if (juce::isPositiveAndBelow (i, (int) tracks.size()))
        {
            dead = std::move (tracks[(size_t) i]);
            tracks.erase (tracks.begin() + i);
        }
    }

    void prepare (PluginSlot& s)
    {
        if (s.instance == nullptr) return;
        s.instance->enableAllBuses();
        s.instance->setPlayHead (this);
        s.instance->setRateAndBufferSizeDetails (sampleRate, blockSize);
        s.instance->prepareToPlay (sampleRate, blockSize);
    }

    // ---- trasporto
    void play()   { playing = true; }
    void stop()
    {
        if (! playing) { position = 0.0; return; }   // secondo Stop = torna all'inizio
        playing = false;
        finishRecording();
    }
    void toggleRecord()
    {
        if (recording) { finishRecording(); return; }
        startRecording();
    }
    void seek (double beat) { position = juce::jmax (0.0, beat); needsNotesOff = true; }
    void panic() { needsPanic = true; }

    void startRecording()
    {
        const juce::ScopedLock sl (lock);
        takes.clear();
        recordStart = position;
        for (auto& t : tracks)
        {
            if (! t->arm) continue;
            if (t->isAudio && t->instrument)
            {
                auto notes = std::make_unique<Take>();
                notes->track = t.get(); notes->start = recordStart;
                takes.push_back (std::move (notes));
            }
            auto take = std::make_unique<Take>();
            take->track = t.get();
            take->start = recordStart;
            take->isAudio = t->isAudio;
            if (t->isAudio)
            {
                recordFolder.createDirectory();
                take->file = recordFolder.getNonexistentChildFile (t->name + " "
                               + juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S"), ".wav");
                std::unique_ptr<juce::OutputStream> os (take->file.createOutputStream());
                if (os == nullptr) continue;
                juce::WavAudioFormat wav;
                auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions().withSampleRate (sampleRate)
                                                      .withNumChannels (2).withBitsPerSample (24));
                if (w == nullptr) continue;
                take->writer = std::make_unique<juce::AudioFormatWriter::ThreadedWriter> (w.release(), writerThread, 1 << 17);
            }
            takes.push_back (std::move (take));
        }
        if (takes.empty()) return;
        recording = true;
        playing = true;
    }

    void finishRecording()
    {
        std::vector<std::unique_ptr<Take>> done;
        double end = 0;
        {
            const juce::ScopedLock sl (lock);
            if (! recording) return;
            recording = false;
            done.swap (takes);
            end = juce::jmax ((double) position, recordStart);
        }
        for (auto& take : done)
        {
            Clip c;
            c.start = take->start;
            if (take->isAudio)
            {
                take->writer.reset();                  // chiude il file
                auto data = std::make_shared<AudioData>();
                if (! loadAudio (take->file, *data)) continue;
                if (take->track->instrument && data->buffer.getMagnitude (0, data->buffer.getNumSamples()) < 0.001f)
                    continue;                          // nessun microfono: restano solo le note
                c.length = data->buffer.getNumSamples() / data->sampleRate * bpm / 60.0;
                c.audio = data;
            }
            else
            {
                double last = juce::jmax (end, take->furthest);
                for (auto& [key, idx] : take->open) take->notes[idx].length = juce::jmax (0.05, last - c.start - take->notes[idx].start);
                if (take->notes.empty() && take->events.empty()) continue;
                c.length = juce::jmax (1.0, std::ceil (last - c.start));
                c.notes = std::move (take->notes);
                c.events = std::move (take->events);
            }
            const juce::ScopedLock sl (lock);
            take->track->clips.push_back (std::move (c));
        }
        if (onChange) juce::MessageManager::callAsync (onChange);
    }
    std::function<void()> onChange;

    // ---- callback audio
    void audioDeviceAboutToStart (juce::AudioIODevice* d) override
    {
        setFormat (d->getCurrentSampleRate(), d->getCurrentBufferSizeSamples());
    }
    void setFormat (double sr, int block)
    {
        const juce::ScopedLock sl (lock);
        sampleRate = sr; blockSize = block;
        for (auto& t : tracks)
        {
            t->live.reset (sr);
            if (t->instrument) prepare (*t->instrument);
            for (auto& e : t->effects) prepare (*e);
        }
        for (auto& e : masterEffects) prepare (*e);
    }
    void audioDeviceStopped() override {}

    void audioDeviceIOCallbackWithContext (const float* const* in, int numIn, float* const* out, int numOut,
                                           int n, const juce::AudioIODeviceCallbackContext&) override
    {
        juce::ScopedNoDenormals noDenormals;
        // Windows puo' chiedere blocchi piu' lunghi del previsto: li spezziamo
        std::array<const float*, 64> part {};
        const int inputs = juce::jmin (numIn, (int) part.size());
        for (int done = 0; done < n;)
        {
            const int count = juce::jmin (n - done, juce::jmax (16, blockSize));
            for (int c = 0; c < inputs; ++c) part[(size_t) c] = in[c] != nullptr ? in[c] + done : nullptr;
            output.setSize (2, count, false, false, true);
            process (part.data(), inputs, output);
            for (int c = 0; c < numOut; ++c)
                if (out[c] != nullptr)
                {
                    if (c < 2) juce::FloatVectorOperations::copy (out[c] + done, output.getReadPointer (c), count);
                    else juce::FloatVectorOperations::clear (out[c] + done, count);
                }
            if (numOut == 1 && out[0] != nullptr)
            {
                juce::FloatVectorOperations::add (out[0] + done, output.getReadPointer (1), count);
                juce::FloatVectorOperations::multiply (out[0] + done, 0.5f, count);
            }
            done += count;
        }
    }

    // un plugin difettoso non deve rovinare tutto il mix
    static bool isSane (const juce::AudioBuffer<float>& b)
    {
        for (int c = 0; c < b.getNumChannels(); ++c)
        {
            const auto* d = b.getReadPointer (c);
            for (int i = 0; i < b.getNumSamples(); ++i)
                if (! (std::abs (d[i]) < 64.0f)) return false;
        }
        return true;
    }

    // una porzione lineare del blocco: [beat, beat+len) a partire dal campione offset
    struct Segment { double beat, len; int offset, samples; bool wrapped; };

    void process (const float* const* in, int numIn, juce::AudioBuffer<float>& mix)
    {
        const int n = mix.getNumSamples();
        mix.clear();
        const juce::ScopedLock sl (lock);
        const bool run = playing;
        const double perSample = bpm / 60.0 / sampleRate;
        double pos = position;
        blockBeat = pos;

        Segment seg[8];
        int numSeg = 0;
        if (run)
        {
            int done = 0;
            bool wrapped = false;
            while (done < n && numSeg < 8)
            {
                int count = n - done;
                const double le = loopEnd, ls = loopStart;
                const bool loop = looping && le - ls >= 0.25 && pos < le;
                if (loop) count = juce::jmin (count, juce::jmax (1, (int) std::ceil ((le - pos) / perSample)));
                seg[numSeg++] = { pos, count * perSample, done, count, wrapped };
                pos += count * perSample;
                done += count;
                wrapped = loop && pos >= le - 1.0e-9;
                if (wrapped) pos = ls;
            }
        }

        bool anySolo = false;
        for (auto& t : tracks) anySolo = anySolo || t->solo;
        const bool notesOff = needsNotesOff.exchange (false) || (wasRunning && ! run);
        const bool panicNow = needsPanic.exchange (false);
        wasRunning = run;

        for (auto& tp : tracks)
        {
            auto& t = *tp;
            auto& midi = t.midiBuffer; auto& live = t.liveBuffer;
            midi.clear(); live.clear();
            t.live.removeNextBlockOfMessages (live, n);

            if (notesOff || panicNow) releaseNotes (t, midi, 0);
            if (panicNow)
                for (int ch = 1; ch <= 16; ++ch)
                {
                    midi.addEvent (juce::MidiMessage::controllerEvent (ch, 64, 0), 0);
                    midi.addEvent (juce::MidiMessage::allNotesOff (ch), 0);
                    midi.addEvent (juce::MidiMessage::allSoundOff (ch), 0);
                }

            auto& audio = t.mixBuffer;
            audio.setSize (2, n, false, false, true);
            audio.clear();
            for (int s = 0; s < numSeg; ++s)
            {
                if (seg[s].wrapped) releaseNotes (t, midi, seg[s].offset);
                renderClips (t, seg[s], perSample, midi, audio);
            }

            if (recording && run)
                for (auto& take : takes)
                {
                    if (take->track != &t) continue;
                    if (take->isAudio)
                    {
                        const float* chans[2] = { inputChannel (t, 0, in, numIn), inputChannel (t, 1, in, numIn) };
                        if (take->writer != nullptr && chans[0] != nullptr) take->writer->write (chans, n);
                    }
                    else
                        for (auto m : live) record (*take, m.getMessage(), pos - (n - m.samplePosition) * perSample);
                }
            midi.addEvents (live, 0, n, 0);

            if (t.isAudio)
            {
                const float* left = inputChannel (t, 0, in, numIn);
                float peak = 0.0f;
                if (left != nullptr)
                {
                    const auto range = juce::FloatVectorOperations::findMinAndMax (left, n);
                    peak = juce::jmax (-range.getStart(), range.getEnd());
                }
                t.inputLevel = juce::jmax (peak, t.inputLevel * 0.85f);
                if (t.monitor)                          // ascolto del microfono / strumento
                    for (int c = 0; c < 2; ++c)
                        if (auto* src = inputChannel (t, c, in, numIn)) audio.addFrom (c, 0, src, n);
            }

            if (t.instrument && t.isAudio)          // lo strumento si aggiunge all'audio della traccia
            {
                auto& played = t.playedBuffer;
                played.setSize (2, n, false, false, true);
                played.clear();
                runPlugin (*t.instrument, played, midi, true);
                for (int c = 0; c < 2; ++c) audio.addFrom (c, 0, played, c, 0, n);
            }
            else if (t.instrument) runPlugin (*t.instrument, audio, midi, true);
            else if (! t.isAudio) t.synth.render (audio, midi, sampleRate);
            for (auto& e : t.effects) runPlugin (*e, audio, midi, false);

            if (! isSane (audio)) audio.clear();
            const bool audible = ! t.mute && (! anySolo || t.solo);
            const float g = audible ? faderToGain (t.volume) : 0.0f;
            const float gl = g * juce::jmin (1.0f, 1.0f - t.pan), gr = g * juce::jmin (1.0f, 1.0f + t.pan);
            audio.applyGain (0, 0, n, gl);
            audio.applyGain (1, 0, n, gr);
            t.level = juce::jmax (audio.getMagnitude (0, n), t.level * 0.85f);
            for (int c = 0; c < 2; ++c) mix.addFrom (c, 0, audio, c, 0, n);
        }

        juce::MidiBuffer none;
        for (auto& e : masterEffects) runPlugin (*e, mix, none, false);
        if (! isSane (mix)) mix.clear();
        mix.applyGain (faderToGain (master));
        if (metronome && run)
            for (int s = 0; s < numSeg; ++s) click (mix, seg[s], perSample);
        limit (mix);
        masterLevel = juce::jmax (mix.getMagnitude (0, n), masterLevel * 0.85f);
        if (run) position = pos;
    }

    // esporta il mix in WAV (fuori dal tempo reale). La scheda audio va staccata prima.
    bool exportWav (const juce::File& file)
    {
        double end = 0;
        for (auto& t : tracks) for (auto& c : t->clips) end = juce::jmax (end, c.start + c.length);
        if (end <= 0) return false;
        file.deleteFile();
        std::unique_ptr<juce::OutputStream> os (file.createOutputStream());
        if (os == nullptr) return false;
        juce::WavAudioFormat wav;
        auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions().withSampleRate (sampleRate)
                                              .withNumChannels (2).withBitsPerSample (24));
        if (w == nullptr) return false;
        const double oldPos = position; const bool oldLoop = looping, oldClick = metronome;
        looping = false; metronome = false; position = 0.0; playing = true;
        auto offline = [this] (bool b) {
            for (auto& t : tracks) { if (t->instrument) t->instrument->instance->setNonRealtime (b);
                                     for (auto& e : t->effects) e->instance->setNonRealtime (b); }
            for (auto& e : masterEffects) e->instance->setNonRealtime (b);
        };
        offline (true);
        juce::AudioBuffer<float> buf (2, blockSize);
        const juce::int64 total = (juce::int64) ((end * 60.0 / bpm + 2.0) * sampleRate);   // + 2 s di coda
        bool ok = true;
        for (juce::int64 done = 0; done < total && ok; done += blockSize)
        {
            process (nullptr, 0, buf);
            ok = w->writeFromAudioSampleBuffer (buf, 0, (int) juce::jmin ((juce::int64) blockSize, total - done));
        }
        offline (false);
        playing = false; needsNotesOff = true; position = oldPos; looping = oldLoop; metronome = oldClick;
        return ok;
    }

private:
    struct Take
    {
        Track* track = nullptr;
        bool isAudio = false;
        double start = 0, furthest = 0;
        std::vector<Note> notes;
        std::vector<Event> events;
        std::map<int, size_t> open;
        juce::File file;
        std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter> writer;
    };
    std::vector<std::unique_ptr<Take>> takes;
    double recordStart = 0, blockBeat = 0;
    bool wasRunning = false;
    std::atomic<bool> needsNotesOff { false }, needsPanic { false };
    juce::TimeSliceThread writerThread { "registrazione" };

    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo p;
        p.setBpm ((double) bpm);
        p.setTimeSignature (TimeSignature { 4, 4 });
        p.setPpqPosition (blockBeat);
        p.setPpqPositionOfLastBarStart (std::floor (blockBeat / 4.0) * 4.0);
        p.setTimeInSeconds (blockBeat * 60.0 / bpm);
        p.setTimeInSamples ((juce::int64) (blockBeat * 60.0 / bpm * sampleRate));
        p.setIsPlaying (playing);
        p.setIsRecording (recording);
        p.setIsLooping (looping);
        p.setLoopPoints (LoopPoints { loopStart, loopEnd });
        return p;
    }

    static const float* inputChannel (const Track& t, int side, const float* const* in, int numIn)
    {
        if (in == nullptr || t.input < 0 || t.input >= numIn) return nullptr;
        const int ch = t.stereoInput && side == 1 && t.input + 1 < numIn ? t.input + 1 : t.input;
        return in[ch];
    }

    static void releaseNotes (Track& t, juce::MidiBuffer& midi, int offset)
    {
        for (auto& [ch, note] : t.sounding) midi.addEvent (juce::MidiMessage::noteOff (ch, note), offset);
        t.sounding.clear();
    }

    void renderClips (Track& t, const Segment& s, double perSample, juce::MidiBuffer& midi, juce::AudioBuffer<float>& audio)
    {
        const double a = s.beat, b = s.beat + s.len;
        auto at = [&] (double beat) { return s.offset + juce::jlimit (0, s.samples - 1, (int) ((beat - a) / perSample)); };
        for (auto& c : t.clips)
        {
            if (c.start >= b || c.start + c.length < a) continue;
            if (c.audio != nullptr)
            {
                auto& src = c.audio->buffer;
                const double secPerBeat = 60.0 / bpm;
                for (int i = 0; i < s.samples; ++i)
                {
                    const double beat = a + i * perSample;
                    if (beat < c.start || beat >= c.start + c.length) continue;
                    const double idx = (beat - c.start) * secPerBeat * c.audio->sampleRate;
                    const int k = (int) idx;
                    if (k < 1 || k + 2 >= src.getNumSamples()) continue;
                    const float f = (float) (idx - k);
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        const float* d = src.getReadPointer (ch) + k - 1;
                        const float c1 = 0.5f * (d[2] - d[0]), c2 = d[0] - 2.5f * d[1] + 2.0f * d[2] - 0.5f * d[3],
                                    c3 = 0.5f * (d[3] - d[0]) + 1.5f * (d[1] - d[2]);
                        audio.addSample (ch, s.offset + i, ((c3 * f + c2) * f + c1) * f + d[1]);
                    }
                }
                continue;
            }
            // prima le note-off, poi eventi e note-on
            for (auto& nt : c.notes)
            {
                if (nt.start >= c.length) continue;
                const double off = c.start + juce::jmin (nt.start + nt.length, c.length);
                if (off >= a && off < b)
                {
                    auto it = std::find (t.sounding.begin(), t.sounding.end(), std::make_pair (nt.channel, nt.pitch));
                    if (it != t.sounding.end())
                    {
                        midi.addEvent (juce::MidiMessage::noteOff (nt.channel, nt.pitch), at (off));
                        t.sounding.erase (it);
                    }
                }
            }
            for (auto& e : c.events)
                if (c.start + e.beat >= a && c.start + e.beat < b && e.beat < c.length)
                    midi.addEvent (e.message, at (c.start + e.beat));
            for (auto& nt : c.notes)
            {
                const double on = c.start + nt.start;
                if (on >= a && on < b && nt.start < c.length)
                {
                    midi.addEvent (juce::MidiMessage::noteOn (nt.channel, nt.pitch, nt.velocity), at (on));
                    t.sounding.emplace_back (nt.channel, nt.pitch);
                    const double off = c.start + juce::jmin (nt.start + nt.length, c.length);
                    if (off < b)
                    {
                        midi.addEvent (juce::MidiMessage::noteOff (nt.channel, nt.pitch), at (off));
                        t.sounding.pop_back();
                    }
                }
            }
        }
    }

    static void record (Take& k, const juce::MidiMessage& m, double beat)
    {
        const double rel = juce::jmax (0.0, beat - k.start);
        k.furthest = juce::jmax (k.furthest, beat);
        const int key = m.getChannel() * 128 + m.getNoteNumber();
        if (m.isNoteOn() || m.isNoteOff())
        {
            auto it = k.open.find (key);
            if (it != k.open.end())
            {
                auto& n = k.notes[it->second];
                double len = rel - n.start;
                if (len < 0) len += 0.25;              // nota a cavallo del loop
                n.length = juce::jmax (0.05, len);
                k.open.erase (it);
            }
            if (m.isNoteOn())
            {
                k.open[key] = k.notes.size();
                k.notes.push_back ({ rel, 0.25, m.getNoteNumber(), m.getFloatVelocity(), m.getChannel() });
            }
        }
        else if (! m.isSysEx())
            k.events.push_back ({ rel, m });
    }

    void runPlugin (PluginSlot& s, juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi, bool isInstrument)
    {
        auto* p = s.instance.get();
        if (p == nullptr) return;
        const int n = audio.getNumSamples();
        auto& io = s.scratch;
        io.setSize (juce::jmax (2, p->getTotalNumInputChannels(), p->getTotalNumOutputChannels()), n, false, false, true);
        io.clear();
        for (int c = 0; c < 2; ++c) io.copyFrom (c, 0, audio, c, 0, n);
        const juce::ScopedLock pl (p->getCallbackLock());
        if (p->isSuspended()) return;
        if (s.bypass) { if (isInstrument) audio.clear(); return; }
        juce::MidiBuffer copy (midi);
        p->processBlock (io, copy);
        const int outs = p->getTotalNumOutputChannels();
        if (outs <= 0) return;
        for (int c = 0; c < 2; ++c) audio.copyFrom (c, 0, io, juce::jmin (c, outs - 1), 0, n);
    }

    // limitatore: tante tracce sommate non devono distorcere
    juce::AudioBuffer<float> output;
    float limiterGain = 1.0f;
    void limit (juce::AudioBuffer<float>& mix)
    {
        const int n = mix.getNumSamples();
        const float peak = mix.getMagnitude (0, n);
        const float target = peak > 0.97f ? 0.97f / peak : 1.0f;
        const float next = target < limiterGain ? target : juce::jmin (target, limiterGain + (float) n / (float) sampleRate * 2.0f);
        mix.applyGainRamp (0, n, target < limiterGain ? target : limiterGain, next);
        limiterGain = next;
    }

    void click (juce::AudioBuffer<float>& mix, const Segment& s, double perSample)
    {
        const double clickLen = 0.03 * bpm / 60.0;
        for (int i = 0; i < s.samples; ++i)
        {
            const double beat = s.beat + i * perSample, frac = beat - std::floor (beat);
            if (frac >= clickLen) continue;
            const double sec = frac * 60.0 / bpm;
            const double hz = ((int) beat % 4 == 0) ? 1760.0 : 1100.0;
            const float v = (float) (0.3 * std::sin (juce::MathConstants<double>::twoPi * hz * sec) * (1.0 - frac / clickLen));
            for (int c = 0; c < 2; ++c) mix.addSample (c, s.offset + i, v);
        }
    }
};
