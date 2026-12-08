// FH Kick Duck: Wörterbuch Englisch/Deutsch (Schlüssel, Englisch, Deutsch). Anleitung: FH Kit\I18N.md.
// Preset-Namen: Schlüssel = bisheriger deutscher Name (steht so in gespeicherten Projekten), nie ändern.
#include "PbI18n.h"

const pb::i18n::Table& pb::i18n::pluginStrings()
{
    static const Table table {
        // Parameter (Host und Editor)
        { "param.mix",      "Mix",              "Mix" },
        { "param.rate",     "Rate",             "Takt" },
        { "param.trigger",  "Trigger",          "Auslöser" },
        { "param.loop",     "Loop",             "Loop" },
        { "param.shape",    "Curve",            "Kurve" },
        { "param.shift",    "Offset",           "Versatz" },
        { "param.band",     "Band",             "Band" },
        { "param.bandHz",   "Band Freq",        "Band-Frequenz" },
        { "param.listen",   "Band Listen",      "Band abhören" },
        { "param.autopol",  "Auto Polarity",    "Auto-Polarität" },
        { "param.polMode",  "Transition",       "Übergang" },
        { "param.cpts",     "Curve Points",     "Kurvenpunkte" },
        { "param.c1x",     "Curve P1 X",     "Kurve P1 X" },
        { "param.c1y",     "Curve P1 Y",     "Kurve P1 Y" },
        { "param.c1b",     "Curve P1 Bend",  "Kurve P1 Biegung" },
        { "param.c2x",     "Curve P2 X",     "Kurve P2 X" },
        { "param.c2y",     "Curve P2 Y",     "Kurve P2 Y" },
        { "param.c2b",     "Curve P2 Bend",  "Kurve P2 Biegung" },
        { "param.c3x",     "Curve P3 X",     "Kurve P3 X" },
        { "param.c3y",     "Curve P3 Y",     "Kurve P3 Y" },
        { "param.c3b",     "Curve P3 Bend",  "Kurve P3 Biegung" },
        { "param.c4x",     "Curve P4 X",     "Kurve P4 X" },
        { "param.c4y",     "Curve P4 Y",     "Kurve P4 Y" },
        { "param.c4b",     "Curve P4 Bend",  "Kurve P4 Biegung" },
        { "param.c5x",     "Curve P5 X",     "Kurve P5 X" },
        { "param.c5y",     "Curve P5 Y",     "Kurve P5 Y" },
        { "param.c5b",     "Curve P5 Bend",  "Kurve P5 Biegung" },
        { "param.c6x",     "Curve P6 X",     "Kurve P6 X" },
        { "param.c6y",     "Curve P6 Y",     "Kurve P6 Y" },
        { "param.c6b",     "Curve P6 Bend",  "Kurve P6 Biegung" },
        { "param.c7x",     "Curve P7 X",     "Kurve P7 X" },
        { "param.c7y",     "Curve P7 Y",     "Kurve P7 Y" },
        { "param.c7b",     "Curve P7 Bend",  "Kurve P7 Biegung" },
        { "param.c8x",     "Curve P8 X",     "Kurve P8 X" },
        { "param.c8y",     "Curve P8 Y",     "Kurve P8 Y" },
        { "param.c8b",     "Curve P8 Bend",  "Kurve P8 Biegung" },
        { "choice.polMode.align", "Align 808",  "808 ausrichten" },
        { "choice.polMode.merge", "Merge",      "Verschmelzen" },

        // Auswahl: Kurvenformen (Reihenfolge = gespeicherter Index)
        { "choice.shape.soft",     "Soft",       "Weich" },
        { "choice.shape.linear",   "Linear",     "Linear" },
        { "choice.shape.fast",     "Fast",       "Schnell" },
        { "choice.shape.veryFast", "Very Fast",  "Sehr schnell" },
        { "choice.shape.slow",     "Slow",       "Langsam" },
        { "choice.shape.verySlow", "Very Slow",  "Sehr langsam" },
        { "choice.shape.late",     "Late",       "Spät" },
        { "choice.shape.hold",     "Hold",       "Halten" },
        { "choice.shape.step",     "Step",       "Stufe" },
        { "choice.shape.edge",     "Edge",       "Kante" },
        { "choice.shape.breathe",  "Breathe",    "Atmen" },
        { "choice.shape.pump",     "Pump",       "Pumpe" },
        { "choice.shape.double",   "Double",     "Doppelt" },
        { "choice.shape.wave",     "Wave",       "Welle" },
        { "choice.shape.peak",     "Peak",       "Spitze" },
        { "choice.shape.reverse",  "Reverse",    "Umgekehrt" },
        { "choice.shape.custom",   "Custom",     "Eigene" },

        // Presets (Schlüssel = bisheriger Name)
        { "Rhythmus",                   "Rhythm",                       "Rhythmus" },
        { "Sanft pumpen",               "Gentle Pump",                  "Sanft pumpen" },
        { "Klassisch Viertel",          "Classic Quarter",              "Klassisch Viertel" },
        { "Tief und hart",              "Deep and Hard",                "Tief und hart" },
        { "Nur Sub ducken",             "Duck Sub Only",                "Nur Sub ducken" },
        { "Bass unter 150 Hz",          "Bass below 150 Hz",            "Bass unter 150 Hz" },
        { "Kick-Platz im Mix",          "Room for the Kick",            "Kick-Platz im Mix" },
        { "Kick am Sidechain",          "Kick at Sidechain",            "Kick am Sidechain" },
        { "Kick + 808 Auto-Polarität",  "Kick + 808 Auto Polarity",     "Kick + 808 Auto-Polarität" },
        { "MIDI-Kick",                  "MIDI Kick",                    "MIDI-Kick" },
        { "Achtel-Pumpe",               "Eighth Pump",                  "Achtel-Pumpe" },
        { "Halbe atmen",                "Breathing Halves",             "Halbe atmen" },
        { "Ganzer Takt Swell",          "Full Bar Swell",               "Ganzer Takt Swell" },
        { "Umgekehrt",                  "Reverse",                      "Umgekehrt" },

        // Auslöser
        // Profi-Linie (kdui in Plugin.cpp)
        { "label.listen",       "Listen",       "Abhören" },
        { "label.freq",         "Freq",         "Freq" },
        { "label.track",        "Track",        "Spur" },
        { "label.sidechain",    "Sidechain",    "Sidechain" },
        { "tip.trigger",        "Trigger: Sync = song tempo, MIDI = notes, Audio = kicks at the sidechain",
                                "Auslöser: Sync = Song-Tempo, MIDI = Noten, Audio = Kicks im Sidechain" },
        { "label.edited",       "edited",       "bearbeitet" },
        { "tip.resetEdit",      "Reset: discard your changes and go back to the original curve",
                                "Zurücksetzen: Änderungen verwerfen, zurück zur Vorlage" },
        { "tip.tileEdited",     "Curve {0}: {1} (edited - your version is kept, the reset button restores the original)",
                                "Kurve {0}: {1} (bearbeitet - deine Fassung bleibt, der Zurücksetzen-Knopf holt die Vorlage zurück)" },
        { "label.trigger",      "TRIGGER",      "AUSLÖSER" },
        { "tip.trigger.sync",   "Sync: ducks in time with the song tempo, every {0}. Needs no signal, only a playing song.",
                                "Sync: duckt im Songtempo, alle {0}. Braucht kein Signal, nur einen laufenden Song." },
        { "tip.trigger.midi",   "MIDI: ducks on every MIDI note that reaches this plugin (route the kick's notes here).",
                                "MIDI: duckt bei jeder MIDI-Note, die dieses Plugin erreicht (die Noten der Kick hierher leiten)." },
        { "tip.trigger.audio",  "Audio: ducks on every kick at the sidechain input. Without a sidechain it listens to this track "
                                "and tells kicks from 808 notes.",
                                "Audio: duckt bei jeder Kick am Sidechain-Eingang. Ohne Sidechain hört es auf diese Spur "
                                "und unterscheidet Kicks von 808-Noten." },
        { "tip.loop",           "Loop (Sync only): on = the curve repeats every step, off = once per bar. "
                                "MIDI and Audio play the curve once per trigger.",
                                "Loop (nur bei Sync): an = Kurve wiederholt sich jeden Schritt, aus = einmal pro Takt. "
                                "MIDI und Audio spielen die Kurve je Auslöser einmal." },
        { "status.syncLoop",    "Ducks in time: every {0}",                         "Duckt im Takt: alle {0}" },
        { "status.syncBar",     "Ducks once per bar, curve {0} long",               "Duckt einmal pro Takt, Kurve {0} lang" },
        { "status.syncStopped", "Sync: waiting for the song to play",               "Sync: wartet auf den laufenden Song" },
        { "status.midi",        "Ducks on every MIDI note",                         "Duckt bei jeder MIDI-Note" },
        { "status.audioSc",     "Ducks on every kick at the sidechain",             "Duckt bei jeder Kick im Sidechain" },
        { "status.audioIn",     "No sidechain: ducks on kicks found in this track", "Kein Sidechain: duckt bei Kicks in dieser Spur" },
        { "label.sum",          "SUM",                                              "SUMME" },

        // Anzeige
        { "label.bandFreq",     "BAND FREQ",        "BAND-FREQUENZ" },
        { "label.offset",       "OFFSET {0}",       "VERSATZ {0}" },
        { "label.without",      "without",          "ohne" },
        { "label.with",         "with",             "mit" },
        { "tip.wave",           "The real signal of one pass: bright = output, faint yellow = input before ducking, blue = kick. "
                                "Line: duck curve, marks on top: detected kick / 808. Drag sideways to shift the curve, double-click = no offset.",
                                "Das echte Signal eines Durchlaufs: hell = Ausgang, blassgelb = Eingang vor dem Ducking, blau = Kick. "
                                "Linie: Duck-Kurve, Marken oben: erkannte Kick / 808. Waagrecht ziehen verschiebt die Kurve, Doppelklick = kein Versatz." },
        { "tip.customEdit",     "Edit the curve here, whichever curve is selected: click = add a point (up to 8), drag a point, double-click "
                                "or right-click = delete, drag a small ring between two points = bend that part (double-click = straight), "
                                "Shift + drag = offset. Editing a template makes your own version of it; the template itself stays.",
                                "Kurve hier bearbeiten, egal welche gewählt ist: Klick = Punkt setzen (bis 8), Punkt ziehen, Doppelklick "
                                "oder Rechtsklick = löschen, kleinen Ring zwischen zwei Punkten ziehen = Abschnitt biegen (Doppelklick = gerade), "
                                "Umschalt + Ziehen = Versatz. Wer eine Vorlage bearbeitet, bekommt eine eigene Fassung; die Vorlage bleibt." },
        { "hint.customEdit",    "Click: add point · drag: move · double-click: delete · drag ring: bend · Shift + drag: offset",
                                "Klick: Punkt setzen · Ziehen: verschieben · Doppelklick: löschen · Ring ziehen: biegen · Umschalt + Ziehen: Versatz" },
        { "label.viewCurve",    "CURVE",            "KURVE" },
        { "label.viewResult",   "RESULT",           "ERGEBNIS" },
        { "tip.viewCurve",      "Curve: the duck curve over the real signal (draw your own curve here)",
                                "Kurve: die Duck-Kurve über dem echten Signal (hier die eigene Kurve zeichnen)" },
        { "tip.viewResult",     "Result: the last pass exactly as it comes out, kick and 808 joined, zoomable to the transition",
                                "Ergebnis: der letzte Durchlauf genau so, wie er herauskommt, Kick und 808 verbunden, zoombar bis auf den Übergang" },
        { "status.result",      "Kick + 808 as they come out · wheel: zoom · drag: move · double-click: transition",
                                "Kick + 808 am Ausgang · Rad: Zoom · Ziehen: schieben · Doppelklick: Übergang" },
        { "status.resultEmpty", "Waiting for the next kick …",     "Wartet auf die nächste Kick …" },
        { "label.handover",     "HANDOVER",         "ÜBERGABE" },
        { "tip.result",         "Bright: kick + 808 together (what you hear), blue: kick, yellow: 808. Dashed line: where the 808 takes over. "
                                "Mouse wheel = zoom, drag = move, double-click = transition / whole pass.",
                                "Hell: Kick + 808 zusammen (was man hört), blau: Kick, gelb: 808. Gestrichelt: hier übernimmt die 808. "
                                "Mausrad = Zoom, Ziehen = verschieben, Doppelklick = Übergang / ganzer Durchlauf." },
        { "label.makeCustom",   "AS OWN",           "ALS EIGENE" },
        { "tip.makeCustom",     "Use the selected curve as the starting point of your own curve and edit it in the big display",
                                "Gewählte Kurve als Startpunkt der eigenen Kurve übernehmen und in der großen Anzeige bearbeiten" },
        { "tip.customTile",     "Your own curve: draw it in the big display", "Eigene Kurve: in der großen Anzeige zeichnen" },
        { "tip.prevShape",      "Previous curve",                               "Vorige Kurve" },
        { "tip.nextShape",      "Next curve",                                   "Nächste Kurve" },
        { "tip.shiftLeft",      "Shift the curve left (1 %, with Shift 5 %)",   "Kurve nach links schieben (1 %, mit Umschalt 5 %)" },
        { "tip.shiftRight",     "Shift the curve right (1 %, with Shift 5 %)",  "Kurve nach rechts schieben (1 %, mit Umschalt 5 %)" },
        { "tip.tile",           "Curve {0}: {1}",                               "Kurve {0}: {1}" },
        { "tip.mix",            "Mix: how deep the curve ducks (0 % = not at all, 100 % = fully)",
                                "Mix: wie tief die Kurve absenkt (0 % = gar nicht, 100 % = ganz)" },
        { "tip.band",           "Band: duck only below the band frequency, the highs stay",
                                "Band: nur unterhalb der Band-Frequenz ducken, die Höhen bleiben" },
        { "tip.bandHz",         "Band frequency: upper limit of the ducked range (drag the line, wheel = fine, double-click = default)",
                                "Band-Frequenz: obere Grenze des geduckten Bereichs (Linie ziehen, Mausrad = fein, Doppelklick = Standard)" },
        { "tip.listen",         "Listen to the band: hear only the ducked frequency range",
                                "Band abhören: nur den geduckten Frequenzbereich hören" },

        // Auto-Polarität
        { "label.autopol",      "AUTO POLARITY",        "AUTO-POLARITÄT" },
        { "pol.off",            "OFF",                  "AUS" },
        { "pol.noSidechain",    "NO SIDECHAIN",         "KEIN SIDECHAIN" },
        { "pol.listening",      "LISTENING …",          "HÖRT ZU …" },
        { "pol.noBass",         "NO BASS AFTER KICK",   "KEIN BASS NACH KICK" },
        { "pol.inPhase",        "IN PHASE",             "PASST" },
        { "pol.corrected",      "CORRECTED",            "KORRIGIERT" },
        { "pol.flipped",        "Polarity flipped",     "Polarität gedreht" },
        { "pol.normal",         "Polarity normal",      "Polarität normal" },
        { "pol.scopeEmpty",     "Kick to sidechain, 808 on this track", "Kick an den Sidechain, 808 auf diese Spur" },
        { "pol.needsAudio",     "NEEDS AUDIO TRIGGER",  "NUR MIT AUSLÖSER AUDIO" },
        { "pol.merged",         "MERGED",               "VERSCHMOLZEN" },
        { "pol.mergeInfo",      "Tail {0} to {1} Hz",   "Ausklang {0} auf {1} Hz" },
        { "pol.mergeHint",      "Kick lows below 500 Hz now come from here: high-pass the kick track at 500 Hz.",
                                "Die Kick-Tiefen unter 500 Hz kommen jetzt von hier: auf der Kick-Spur Hochpass 500 Hz." },
        { "label.before",       "BEFORE",               "VORHER" },
        { "label.after",        "AFTER",                "NACHHER" },
        { "tip.polarity",       "Auto polarity, kick to the sidechain, 808/bass on this track. Align 808: after each kick it compares the "
                                "low waves where they overlap and flips/shifts the 808 (up to 5 ms) so they add up instead of cancelling. "
                                "Merge: the kick's lows (below 500 Hz) are played here; where the kick fades into the 808, the last 60 ms "
                                "of the kick tail glide into the pitch and phase of the 808 (the 808 itself stays untouched), which takes over without gap, kink or "
                                "cancellation (latency 80 ms, Audio trigger). Picture: before (red) and after (bright). Click = on/off",
                                "Auto-Polarität, Kick an den Sidechain, 808/Bass auf diese Spur. 808 ausrichten: nach jeder Kick werden die "
                                "tiefen Wellen im Überlapp verglichen und die 808 gedreht/verschoben (bis 5 ms), damit sie sich addieren "
                                "statt auslöschen. Verschmelzen: die Tiefen der Kick (unter 500 Hz) spielt dieses Plugin; wo die Kick in "
                                "die 808 übergeht, gleiten die letzten 60 ms des Kick-Ausklangs auf Tonhöhe und Phase der 808 (die 808 selbst bleibt unverändert), die dann "
                                "ohne Loch, Knick oder Auslöschung übernimmt (Latenz 80 ms, Auslöser Audio). Bild: vorher (rot) und "
                                "nachher (hell). Klick = an/aus" },
    };
    return table;
}
