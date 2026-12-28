# Sound Frank One (versione 0.1)

DAW per Windows ispirata a Cakewalk Sonar, con supporto per M-Audio Oxygen Pro 49.

## Installazione su Windows
1. Installa **Visual Studio 2022 Community** (spunta "Sviluppo di applicazioni desktop con C++"), **CMake** e **Git**.
2. Estrai lo zip e fai doppio clic su `compila_windows.bat` (la prima volta serve Internet: scarica JUCE).
3. Il programma e' `Sound Frank One.exe` in `build\SoundFrankOne_artefacts\Release\`.

In alternativa carica la cartella in un repository GitHub: l'azione inclusa compila l'exe da sola.

## Novita'
- Le tracce MIDI senza plugin hanno un suono interno: premi un tasto e senti subito.
- Al primo avvio i plugin VST3 vengono cercati da soli (guarda la barra in basso).
- **MIDI e controller > Configurazione guidata tastiera**: il programma chiede di muovere i controlli uno alla volta.

## Primo avvio
1. **Opzioni > Audio e MIDI**: scegli la scheda audio (ASIO se disponibile, per la latenza piu' bassa).
2. **Opzioni > Plugin: cerca e gestisci > Options > Scan for new or updated VST3 plug-ins**.
3. Seleziona una traccia MIDI e premi **+ Strumento** (per esempio Analog Lab Pro).

## Oxygen Pro 49
1. Collega la tastiera: viene riconosciuta da sola, anche a programma aperto.
2. Sulla tastiera premi **DAW** e scegli un preset basato su **Mackie Control** (per esempio Studio One o Cubase),
   non uno Mackie/HUI (Pro Tools): HUI non e' supportato.
3. Chiudi gli altri programmi musicali: su Windows una porta MIDI puo' essere usata da uno solo.

| Controllo | Funzione (messaggio Mackie) |
|---|---|
| Tasti, pad, pitch, mod wheel, aftertouch, pedale | strumento della traccia selezionata o armata |
| Fader 1-8 / 9 | volume tracce (banco di 8) / master |
| Manopole 1-8 | pan, volume o parametri del plugin (Shift + pad 9-11) |
| Tasti sotto i fader | arma, solo, muto, seleziona (tasto Mode) |
| Play, Stop, Rec, <<, >>, Loop | trasporto (Stop due volte = inizio) |
| Encoder | cambia traccia; premuto apre il plugin |
| Scorciatoie | metronomo, salva, annulla, vista |

Con un plugin aperto le manopole ne controllano i primi 8 parametri.

### Se un controllo non risponde
Apri la scheda **Monitor MIDI**, muovi il controllo e guarda cosa arriva. Poi usa
**MIDI e controller > MIDI Learn** per assegnarlo alla funzione che vuoi.

### Analog Lab Pro
Per usare le assegnazioni interne di Analog Lab (macro, filtro, ecc.) metti la tastiera in modalita'
**Preset**: manopole e fader inviano normali CC al plugin, e puoi usare il MIDI Learn di Analog Lab.

## Uso rapido
- Doppio clic su una traccia MIDI: nuova clip. Piano Roll: clic aggiunge, trascina sposta/allunga, tasto destro cancella.
- Righello: clic sposta il cursore, Shift + trascina imposta il loop.
- Ctrl + rotella zoom, Shift + rotella scorre. Spazio play/stop, R registra, L loop, Q quantizza.

## Plugin supportati
- **VST3**: si'. **LV2**: si'.
- **VST2**: solo se possiedi il vecchio SDK VST2 di Steinberg (non piu' distribuito):
  `cmake -S . -B build -DVST2_SDK_DIR=C:\percorso\vstsdk2.4`
- **AAX** (solo Pro Tools), **CLAP**, **DirectX** e i plugin a **32 bit**: no.

## Limiti di questa versione
Non c'e' ancora: compensazione della latenza dei plugin, automazione, mandate/bus, time-stretch audio,
cambi di tempo, taglio delle clip. Non e' un sostituto completo di Sonar.

## Collaudo
Provata su Linux con un sintetizzatore VST3 di prova e messaggi MIDI simulati.
**Non** ancora provata su Windows, con una Oxygen Pro 49 vera o con Analog Lab.

## Licenza
Usa JUCE: per distribuire o vendere il programma serve rispettare l'AGPLv3 oppure avere una licenza JUCE.
