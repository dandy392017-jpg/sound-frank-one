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

    view->startGuide();
    c.handle (keys, juce::MidiMessage (0xb0, 50, 127));
    view->nextStep();
    c.handle (keys, juce::MidiMessage (0xb0, 50, 127));
    check (c.isLearning() && c.bindings.size() == 1, "configurazione guidata: lo stesso controllo non vale due volte");
    view->endGuide();
    c.clearBindings();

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

    std::cout << (failures == 0 ? "TUTTO OK" : "ERRORI: " + std::to_string (failures)) << std::endl;
    return failures;
}
