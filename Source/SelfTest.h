#pragma once
// Collaudo automatico:  "Sound Frank One" --selftest <file o cartella del plugin di prova .vst3>
// Simula i messaggi della Oxygen Pro 49 (senza hardware) e verifica il risultato.
static int runSelfTest (const juce::File& plugin)
{
    int failures = 0;
    auto check = [&] (bool ok, const char* what) { std::cout << (ok ? "  OK   " : "  FAIL ") << what << std::endl; failures += ok ? 0 : 1; };

    auto view = std::make_unique<MainView>();
    auto& e = view->session.engine;
    auto& c = view->controller;
    c.closeAll();
    c.clearBindings();
    e.setFormat (48000, 256);
    view->newProject();

    const juce::String keys = "Oxygen Pro 49", daw = "MIDIIN3 (Oxygen Pro 49)";
    auto note = [&] (int n) { c.handle (daw, juce::MidiMessage (0x90, n, 127)); };
    auto cc = [&] (int n, int v) { c.handle (daw, juce::MidiMessage (0xb0, n, v)); };
    juce::AudioBuffer<float> buf (2, 256);
    auto run = [&] (int blocks) { float peak = 0; for (int i = 0; i < blocks; ++i) { juce::Thread::sleep (6); e.process (nullptr, 0, buf); peak = juce::jmax (peak, buf.getMagnitude (0, 256)); } return peak; };

    check (Controller::isControlPort (daw) && ! Controller::isControlPort (keys), "riconoscimento delle porte Oxygen Pro");
    note (94); check (e.playing, "Play");
    note (93); check (! e.playing, "Stop");
    note (86); check (e.looping, "Loop");
    note (86);
    note (89); check (e.metronome, "Metronomo");
    note (89);
    c.handle (daw, juce::MidiMessage (0xe1, 0x7f, 0x7f)); check (e.tracks[1]->volume > 0.99f, "fader 2 -> volume traccia 2");
    c.handle (daw, juce::MidiMessage (0xe8, 0, 0));       check (e.master < 0.001f, "fader 9 -> master");
    c.handle (daw, juce::MidiMessage (0xe8, 0, 0x70));
    cc (16, 5);  check (e.tracks[0]->pan > 0.1f, "manopola 1 oraria -> pan a destra");
    cc (16, 70); check (e.tracks[0]->pan < 0.1f, "manopola 1 antioraria -> pan indietro");
    note (16); check (e.tracks[0]->mute, "tasto fader -> muto");
    note (16);
    note (9);  check (e.tracks[1]->solo, "tasto fader -> solo");
    note (9);
    note (25); check (view->session.selectedTrack == 1, "tasto fader -> selezione");
    note (24);

    c.handle (keys, juce::MidiMessage::noteOn (1, 64, 0.9f));
    check (run (20) > 0.01f, "suono interno senza plugin");
    c.handle (keys, juce::MidiMessage::noteOff (1, 64));
    run (60);
    check (run (10) < 0.001f, "il suono interno si spegne al rilascio");

    view->setMiniLab (false);
    view->startGuide();
    c.handle (keys, juce::MidiMessage (0xb0, 50, 127));
    view->nextStep();
    c.handle (keys, juce::MidiMessage (0xb0, 50, 127));
    check (c.isLearning() && c.bindings.size() == 1, "configurazione guidata: lo stesso controllo non vale due volte");
    view->endGuide();
    c.clearBindings();

    {
        // due file audio su due tracce devono suonare insieme
        const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory);
        juce::Array<juce::File> files;
        for (int k = 0; k < 2; ++k)
        {
            auto f = dir.getChildFile ("sf1-tono" + juce::String (k) + ".wav");
            f.deleteFile();
            juce::AudioBuffer<float> tone (2, 48000);
            for (int i = 0; i < 48000; ++i) for (int ch = 0; ch < 2; ++ch) tone.setSample (ch, i, 0.2f);
            std::unique_ptr<juce::OutputStream> os (f.createOutputStream());
            auto w = juce::WavAudioFormat().createWriterFor (os, juce::AudioFormatWriterOptions().withSampleRate (48000).withNumChannels (2).withBitsPerSample (24));
            w->writeFromAudioSampleBuffer (tone, 0, 48000);
            files.add (f);
        }
        const int before = (int) e.tracks.size();
        auto level = [&] { e.seek (0); e.play(); const float p = run (8); e.stop(); run (4); return p; };
        view->addFile (files[0]);
        const float one = level();
        view->addFile (files[1]);
        const float two = level();
        check ((int) e.tracks.size() == before + 2 && one > 0.05f && two > one * 1.8f, "due tracce audio suonano insieme");
        e.removeTrack (before + 1); e.removeTrack (before);
        view->selectTrack (0);
    }

    {
        // ingressi microfono: la traccia ascolta e registra il canale scelto
        auto& a = *e.tracks[2];
        std::vector<float> silent (256, 0.0f), voice (256, 0.3f);
        const float* in[] = { silent.data(), voice.data() };
        auto feed = [&] (int blocks) { float p = 0; for (int i = 0; i < blocks; ++i) { e.process (in, 2, buf); p = juce::jmax (p, buf.getMagnitude (0, 256)); } return p; };
        a.input = 1; a.monitor = false;
        check (feed (4) < 0.001f && a.inputLevel > 0.2f, "microfono: livello visibile senza ascolto");
        a.monitor = true;
        check (feed (4) > 0.05f, "microfono: ascolto attivo");
        a.monitor = false; a.arm = true;
        e.recordFolder = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("sf1-rec");
        e.seek (0); e.toggleRecord(); feed (100); e.toggleRecord(); e.stop(); feed (2);
        check (a.clips.size() == 1 && a.clips[0].audio && a.clips[0].audio->buffer.getMagnitude (0, a.clips[0].audio->buffer.getNumSamples()) > 0.2f,
               "microfono: registrazione dal secondo ingresso");
        a.clips.clear(); a.arm = false; e.position = 0.0;
        // filtro del dispositivo MIDI
        e.tracks[0]->midiInput = "Altra tastiera";
        c.handle (keys, juce::MidiMessage::noteOn (1, 60, 0.9f));
        check (run (10) < 0.001f, "traccia legata a un'altra tastiera: non suona");
        e.tracks[0]->midiInput = keys;
        c.handle (keys, juce::MidiMessage::noteOn (1, 60, 0.9f));
        check (run (10) > 0.01f, "traccia legata alla Oxygen: suona");
        c.handle (keys, juce::MidiMessage::noteOff (1, 60));
        run (60);
        e.tracks[0]->midiInput.clear();
    }

    auto& fm = view->formats;
    juce::OwnedArray<juce::PluginDescription> found;
    for (auto* f : fm.getFormats())
        if (f->fileMightContainThisPluginType (plugin.getFullPathName()))
            SafeScanner().findPluginTypesFor (*f, found, plugin.getFullPathName());
    check (found.size() == 1, "scansione VST3 in processo separato");
    if (found.size() == 1)
    {
        check (view->loadPlugin (*found[0], true, 0), "caricamento strumento VST3");
        check (view->windows.size() == 1 && c.knobMode == KnobMode::Device, "apertura finestra plugin -> manopole sul plugin");
        auto* p = e.tracks[0]->instrument->instance.get();
        const float before = p->getParameters()[0]->getValue();
        cc (16, 10);
        check (p->getParameters()[0]->getValue() > before + 0.05f, "manopola -> parametro del plugin");

        for (auto ext : { "sf1preset", "vstpreset" })
        {
            auto f = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile (juce::String ("sf1-prova.") + ext);
            auto* param = p->getParameters()[0];
            param->setValueNotifyingHost (0.8f); run (4);
            const bool saved = view->writePreset (*p, f);
            param->setValueNotifyingHost (0.1f); run (4);
            const bool loaded = view->readPreset (*p, f);
            run (4);
            check (saved && loaded && std::abs (param->getValue() - 0.8f) < 0.05f, (juce::String ("salva e carica preset .") + ext).toRawUTF8());
        }

        e.tracks[0]->arm = true;
        note (95); check (e.recording, "Record");
        c.handle (keys, juce::MidiMessage::noteOn (1, 60, 0.9f));
        const float live = run (40);
        check (live > 0.01f, "nota dalla tastiera -> suono");
        c.handle (keys, juce::MidiMessage::noteOff (1, 60));
        c.handle (keys, juce::MidiMessage::controllerEvent (1, 1, 64));
        run (40);
        note (93);
        check (e.tracks[0]->clips.size() == 1 && e.tracks[0]->clips[0].notes.size() == 1, "registrazione MIDI della nota");
        check (e.tracks[0]->clips.size() == 1 && ! e.tracks[0]->clips[0].events.empty(), "registrazione della mod wheel (CC1)");
        run (10);
        e.seek (0); note (94);
        check (run (60) > 0.01f, "riproduzione della clip registrata");
        note (93);
        run (4);
        check (run (10) < 0.001f, "nessuna nota bloccata dopo Stop");

        const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory);
        const auto wav = dir.getChildFile ("sf1-selftest.wav"), prj = dir.getChildFile ("sf1-selftest.sf1");
        e.position = 0.0;
        AudioData data;
        check (e.exportWav (wav) && loadAudio (wav, data) && data.buffer.getMagnitude (0, data.buffer.getNumSamples()) > 0.01f, "esportazione WAV");
        check (view->writeProject (prj), "salvataggio progetto");
        view->newProject();
        check (view->readProject (prj) && e.tracks.size() == 3 && e.tracks[0]->instrument != nullptr
               && e.tracks[0]->clips.size() == 1, "riapertura progetto con plugin e clip");
    }

    c.learn (Act::Play, 0);
    c.handle (keys, juce::MidiMessage (0xb9, 20, 127));
    c.handle (keys, juce::MidiMessage (0xb9, 20, 127));
    check (e.playing, "MIDI Learn di un pulsante");
    note (93);
    c.learn (Act::Volume, 2);
    c.handle (keys, juce::MidiMessage (0xb0, 21, 40));
    c.handle (keys, juce::MidiMessage (0xb0, 21, 127));
    check (e.tracks[2]->volume > 0.0f, "MIDI Learn di una manopola");
    c.clearBindings();

    {
        view->newProject();
        view->selectTrack (2);                                  // traccia audio
        auto& a = *e.tracks[2];
        juce::OwnedArray<juce::PluginDescription> again;
        for (auto* f : fm.getFormats())
            if (f->fileMightContainThisPluginType (plugin.getFullPathName()))
                SafeScanner().findPluginTypesFor (*f, again, plugin.getFullPathName());
        check (again.size() == 1 && view->loadPlugin (*again[0], true, 2) && a.name.startsWith ("Audio"), "strumento VST su traccia audio");
        view->addFile (juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("sf1-tono0.wav"));
        e.removeTrack (3);                                      // riusa il file come clip della traccia 3
        AudioData tone;
        check (loadAudio (juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("sf1-tono0.wav"), tone), "file di prova");
        Clip clip; clip.length = 2; clip.audio = std::make_shared<AudioData> (tone);
        a.clips.push_back (clip);
        e.seek (0); e.play(); const float only = run (8); e.stop(); e.position = 0.0;
        c.handle (keys, juce::MidiMessage::noteOn (1, 60, 0.9f));
        e.play(); const float both = run (8); e.stop(); e.position = 0.0;
        c.handle (keys, juce::MidiMessage::noteOff (1, 60)); run (40);
        check (only > 0.01f && both > only * 1.3f, "audio e strumento suonano insieme");

        a.clips.clear(); a.arm = true; a.input = -1;
        view->setMiniLab (true);
        e.seek (0); note (95); run (4);
        cc (16, 3);                                             // manopola 1
        c.handle (daw, juce::MidiMessage (0xe0, 0x7f, 0x7f));   // fader 1
        note (97);                                              // encoder
        note (83);                                              // click
        run (6); note (93); run (4);
        auto has = [&] (int number, int value) {
            for (auto& cl : a.clips) for (auto& ev : cl.events)
                if (ev.message.isController() && ev.message.getControllerNumber() == number && ev.message.getControllerValue() == value) return true;
            return false; };
        check (has (74, 70), "MiniLab: manopola 1 -> CC 74");
        check (has (82, 127), "MiniLab: fader 1 -> CC 82");
        check (has (114, 65), "MiniLab: encoder -> CC 114");
        check (has (115, 127), "MiniLab: click -> CC 115");
        view->setMiniLab (false);
    }

    {
        // tante tracce audio insieme, blocchi piu' lunghi del previsto, nessuna distorsione
        view->newProject();
        AudioData loud;
        loud.sampleRate = 44100; loud.buffer.setSize (2, 44100 * 60);
        for (int i = 0; i < loud.buffer.getNumSamples(); ++i)
            for (int ch = 0; ch < 2; ++ch) loud.buffer.setSample (ch, i, 0.8f * (float) std::sin (i * 0.031));
        auto shared = std::make_shared<AudioData> (loud);
        for (int k = 0; k < 32; ++k) { auto* t = e.addTrack (true); Clip cl; cl.length = 100; cl.audio = shared; t->clips.push_back (cl); }
        std::vector<float> left (2048), right (2048);
        float* out[] = { left.data(), right.data() };
        e.seek (0); e.play();
        float peak = 0, worstStep = 0;
        const auto start = juce::Time::getMillisecondCounterHiRes();
        for (int block = 0; block < 100; ++block)
        {
            e.audioDeviceIOCallbackWithContext (nullptr, 0, out, 2, 2048, {});
            for (int i = 0; i < 2048; ++i)
            {
                peak = juce::jmax (peak, std::abs (left[(size_t) i]));
                if (i > 0) worstStep = juce::jmax (worstStep, std::abs (left[(size_t) i] - left[(size_t) i - 1]));
            }
        }
        const double ms = juce::Time::getMillisecondCounterHiRes() - start, audioMs = 100 * 2048 / 48.0;
        e.stop(); run (4);
        std::cout << "  32 tracce: " << ms << " ms per " << audioMs << " ms di audio, picco " << peak << std::endl;
        check (peak > 0.5f && peak <= 1.0f && worstStep < 0.1f, "32 tracce sommate: si sentono senza distorsione");
        check (ms < audioMs * 0.5, "32 tracce in tempo reale");
    }

    std::cout << (failures == 0 ? "TUTTO OK" : "ERRORI: " + std::to_string (failures)) << std::endl;
    return failures;
}
