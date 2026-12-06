// Messprogramm für FH Kick Duck - läuft im Release-CI, Release nur wenn alles grün ist.
#include "KickDuckDsp.h"
#include "PbTest.h"

using pbtest::Buffer;
using Settings = KickDuckDsp::Settings;
using Transport = KickDuckDsp::Transport;

namespace
{
    constexpr double sr = 48000.0;
    constexpr int block = 512;
    constexpr int beat = 24000;   // 120 BPM: ein Viertel

    /** Ganzen Puffer in Blöcken verarbeiten. MIDI-Noten an absoluten Positionen, Transport ab ppq 0 (wenn playing). */
    void run (KickDuckDsp& dsp, Buffer& main, const Buffer* sc, const Settings& s, bool playing = false,
              std::vector<int> notes = {}, double startPpq = 0.0)
    {
        for (int pos = 0; pos < main.getNumSamples(); pos += block)
        {
            const int n = juce::jmin (block, main.getNumSamples() - pos);
            Buffer view (main.getArrayOfWritePointers(), main.getNumChannels(), pos, n);
            Buffer scView;
            if (sc != nullptr)
                scView.setDataToReferTo (const_cast<float**> (sc->getArrayOfReadPointers()), sc->getNumChannels(), pos, n);
            juce::MidiBuffer midi;
            for (int note : notes)
                if (note >= pos && note < pos + n)
                    midi.addEvent (juce::MidiMessage::noteOn (1, 36, (juce::uint8) 100), note - pos);
            Transport t;
            t.playing = playing;
            t.bpm = 120.0;
            t.ppq = startPpq + pos / (double) beat;
            t.barStartPpq = std::floor (t.ppq / 4.0) * 4.0;
            dsp.process (view, sc != nullptr ? &scView : nullptr, &midi, s, t);
        }
    }

    Buffer constant (int length, float value)
    {
        Buffer b (2, length);
        for (int ch = 0; ch < 2; ++ch)
            juce::FloatVectorOperations::fill (b.getWritePointer (ch), value, length);
        return b;
    }

    /** Kick (Glide 150 -> 55 Hz, abklingend) an jedem Viertel; dazu ein 808-Bass mit derselben Tonhöhe
        (polarity -1 = verpolt, offsetMs = zeitlich versetzt). */
    void kickAndBass (int beats, Buffer& kick, Buffer& bass, float polarity, double offsetMs)
    {
        const int len = beats * beat;
        kick.setSize (2, len);
        bass.setSize (2, len);
        kick.clear();
        bass.clear();
        auto phaseAt = [] (double t)
        {
            // Integral von f(t) = 55 + 95 e^(-t/15ms)
            return juce::MathConstants<double>::twoPi * (55.0 * t + 95.0 * 0.015 * (1.0 - std::exp (-t / 0.015)));
        };
        for (int b = 0; b < beats; ++b)
            for (int i = 0; i < beat; ++i)
            {
                const double t = i / sr;
                const float k = 0.8f * (float) std::exp (-t / 0.12) * (float) std::sin (phaseAt (t));
                const double tb = t - offsetMs / 1000.0;
                const float fade = (float) juce::jlimit (0.0, 1.0, (0.45 - t) / 0.03);   // Note endet vor der nächsten Kick
                const float bs = tb >= 0.0 ? polarity * 0.5f * fade * (float) std::sin (phaseAt (tb)) : 0.0f;
                for (int ch = 0; ch < 2; ++ch)
                {
                    kick.setSample (ch, b * beat + i, k);
                    bass.setSample (ch, b * beat + i, bs);
                }
            }
    }

    /** Auslöschung im Übergang Kick -> 808: Energie von (Kick + Ausgang) gegen Kick- plus Bass-Energie, in dB.
        0 dB = unabhängig, +3 dB = voll addiert, stark negativ = Auslöschung. Kick um die Latenz verzögert (Host-PDC). */
    float transitionDb (const Buffer& kick, const Buffer& out, int latency, int fromBeat, int toBeat)
    {
        double esum = 0.0, ek = 0.0, eo = 0.0;
        for (int b = fromBeat; b < toBeat; ++b)
            for (int i = (int) (0.02 * sr); i < (int) (0.25 * sr); ++i)
            {
                const int t = b * beat + i + latency;
                if (t >= out.getNumSamples())
                    break;
                const double k = kick.getSample (0, t - latency), o = out.getSample (0, t);
                esum += (k + o) * (k + o);
                ek += k * k;
                eo += o * o;
            }
        return (float) (10.0 * std::log10 ((esum + 1.0e-12) / (ek + eo + 1.0e-12)));
    }

    /** Realistischere Spur: Kick mit Klick (Glide 160 -> 50 Hz) auf jedem Viertel, eine 808 (50 Hz, kein Glide,
        2 ms Anstieg) 200 ms danach für 200 ms, und in jedem zweiten Viertel eine Hi-Hat (Rauschen) bei 450 ms. */
    void kickBassHat (int beats, Buffer& kick, Buffer& bass, Buffer& hat)
    {
        const int len = beats * beat;
        for (auto* b : { &kick, &bass, &hat })
        {
            b->setSize (2, len);
            b->clear();
        }
        juce::Random rng (5);
        for (int b = 0; b < beats; ++b)
            for (int i = 0; i < beat; ++i)
            {
                const double t = i / sr;
                const double ph = juce::MathConstants<double>::twoPi * (50.0 * t + 110.0 * 0.012 * (1.0 - std::exp (-t / 0.012)));
                const float k = 0.8f * (float) std::exp (-t / 0.12) * (float) std::sin (ph)
                              + 0.3f * (float) std::exp (-t / 0.0015) * (rng.nextFloat() * 2.0f - 1.0f);
                const double tb = t - 0.2;
                const float env = tb < 0.0 || tb > 0.2 ? 0.0f : (float) juce::jmin (1.0, tb / 0.002, (0.2 - tb) / 0.02);
                const float bs = 0.6f * env * (float) std::sin (juce::MathConstants<double>::twoPi * 50.0 * tb);
                const double th = t - 0.45;
                const float h = (b % 2 == 1 && th >= 0.0) ? 0.4f * (float) std::exp (-th / 0.01) * (rng.nextFloat() * 2.0f - 1.0f) : 0.0f;
                for (int ch = 0; ch < 2; ++ch)
                {
                    kick.setSample (ch, b * beat + i, k);
                    bass.setSample (ch, b * beat + i, bs);
                    hat.setSample (ch, b * beat + i, h);
                }
            }
    }
}

int main()
{
    pbtest::Report r ("FH Kick Duck");

    //--- Grundlagen -----------------------------------------------------------------------
    {
        KickDuckDsp dsp;
        dsp.prepare (sr, block, 2);
        Settings s;
        auto x = pbtest::silence (1.0, sr);
        run (dsp, x, nullptr, s, true);
        r.check (pbtest::peak (x) < 1.0e-6f, "Stille bleibt still (SYNC läuft)");

        auto n = pbtest::noise (1.0, sr, 1.0f);
        s.band = true;
        s.autoPolarity = true;
        auto scn = pbtest::noise (1.0, sr, 1.0f, 2, 7);
        s.trigger = KickDuckDsp::triggerAudio;
        run (dsp, n, &scn, s);
        r.check (pbtest::allFinite (n), "lautes Rauschen mit Band und Auto-Polarität: keine ungültigen Werte");

        bool shapesOk = true;
        for (int k = 0; k < kickduck::numShapes; ++k)
            for (int i = 0; i <= 100; ++i)
            {
                const float v = kickduck::shape (k, (float) i / 100.0f);
                shapesOk = shapesOk && std::isfinite (v) && v >= 0.0f && v <= 1.0f;
            }
        r.check (shapesOk, "16 Kurvenformen, alle im Bereich 0..1");
    }

    //--- Ducking-Kurve (SYNC, 120 BPM, 1/4, Linear) -----------------------------------------
    {
        KickDuckDsp dsp;
        dsp.prepare (sr, block, 2);
        Settings s;
        s.shapeIndex = 1;   // Linear
        auto x = constant (4 * beat, 0.5f);
        run (dsp, x, nullptr, s, true);
        float worst = 0.0f;
        for (float ph : { 0.1f, 0.25f, 0.5f, 0.75f, 0.9f })
        {
            const float gain = x.getSample (0, 2 * beat + (int) (ph * beat)) / 0.5f;
            worst = juce::jmax (worst, std::abs (gain - ph));
        }
        r.check (worst < 0.01f, "Kurve Linear folgt der Form (größte Abweichung " + pbtest::fmt (worst, 4) + ")");
        r.check (x.getSample (0, 2 * beat + 60) / 0.5f < 0.02f, "Kurvenanfang auf dem Viertel: ganz unten (Tiefe 100 %)");

        KickDuckDsp half;
        half.prepare (sr, block, 2);
        s.depth = 0.5f;
        auto y = constant (4 * beat, 0.5f);
        run (half, y, nullptr, s, true);
        const float g = y.getSample (0, 2 * beat + beat / 4) / 0.5f;
        r.check (pbtest::near (g, 1.0f - 0.5f * 0.75f, 0.01f), "Mix 50 %: Absenkung halb so tief (" + pbtest::fmt (g, 3) + ")");

        // Weich bei halber Länge = 0,5; Raten 1/8 und 1/1
        for (int rate : { 0, 3 })
        {
            KickDuckDsp d2;
            d2.prepare (sr, block, 2);
            Settings s2;
            s2.rate = rate;
            const int len = (int) (kickduck::rateBeats (rate) * beat);
            auto z = constant (2 * len + 4 * block, 0.5f);
            run (d2, z, nullptr, s2, true);
            const float mid = z.getSample (0, len + len / 2) / 0.5f;
            const float start = z.getSample (0, len + 60) / 0.5f;
            r.check (pbtest::near (mid, 0.5f, 0.01f) && start < 0.02f,
                     juce::String (rate == 0 ? "Rate 1/8" : "Rate 1/1") + ": Durchlauf " + juce::String (len) + " Samples, Mitte " + pbtest::fmt (mid, 3));
        }

        // Versatz: +25 % verschiebt die Kurve nach rechts
        KickDuckDsp d3;
        d3.prepare (sr, block, 2);
        Settings s3;
        s3.shapeIndex = 1;
        s3.shift = 0.25f;
        auto w = constant (4 * beat, 0.5f);
        run (d3, w, nullptr, s3, true);
        const float shifted = w.getSample (0, 2 * beat + beat / 2) / 0.5f;
        r.check (pbtest::near (shifted, 0.25f, 0.01f), "Versatz +25 %: Linear bei halber Länge = 0,25 (" + pbtest::fmt (shifted, 3) + ")");
    }

    //--- Trigger-Timing -----------------------------------------------------------------------
    {
        // MIDI: Note bei Sample 10000 -> Absenkung genau dort (Latenz 0), mit Auto-Polarität 5 ms später
        for (bool autoPol : { false, true })
        {
            KickDuckDsp dsp;
            dsp.prepare (sr, block, 2);
            Settings s;
            s.trigger = KickDuckDsp::triggerMidi;
            s.loop = false;
            s.autoPolarity = autoPol;
            auto x = constant (2 * beat, 0.5f);
            run (dsp, x, nullptr, s, false, { 10000 });
            const int lat = dsp.getLatencySamples();
            const int at = 10000 + lat;
            const bool before = x.getSample (0, at - 1) > 0.499f;
            const bool after = x.getSample (0, at + 48) < 0.01f;
            r.check (before && after, "MIDI-Note bei 10000: Absenkung beginnt bei " + juce::String (at) + " (Latenz " + juce::String (lat) + ")");
            // ohne Loop: nach einem Durchlauf wieder voll und bleibt so
            r.check (x.getSample (0, 10000 + lat + beat + 500) > 0.499f && x.getSample (0, 2 * beat - 1) > 0.499f,
                     "MIDI ohne Loop: nach einem Viertel wieder voller Pegel" + juce::String (autoPol ? " (Auto-Polarität an)" : ""));
        }

        // AUDIO: Kick am Sidechain bei 5000 -> Absenkung innerhalb von 1 ms, genau ein Auslöser je Kick
        {
            KickDuckDsp dsp;
            dsp.prepare (sr, block, 2);
            Settings s;
            s.trigger = KickDuckDsp::triggerAudio;
            s.loop = false;
            Buffer kick, bass;
            kickAndBass (4, kick, bass, 1.0f, 0.0);
            // Sidechain verbunden: leises Grundrauschen (-70 dB) von Anfang an, Kicks ab Sample 5000
            Buffer sc = pbtest::noise ((4 * beat + 5000) / sr, sr, 0.0003f, 2, 11);
            for (int ch = 0; ch < 2; ++ch)
                sc.addFrom (ch, 5000, kick, ch, 0, 4 * beat);
            auto x = constant (sc.getNumSamples(), 0.5f);
            const int before = dsp.monitor.kicks.load();
            run (dsp, x, &sc, s);
            int dropAt = -1;
            for (int i = 0; i < 6000; ++i)
                if (x.getSample (0, i) < 0.25f)
                {
                    dropAt = i;
                    break;
                }
            r.check (dropAt >= 5000 && dropAt <= 5000 + 48, "AUDIO: Kick bei 5000, halbe Absenkung bei " + juce::String (dropAt));
            r.check (dsp.monitor.kicks.load() - before == 4, "AUDIO: 4 Kicks -> 4 Auslöser (" + juce::String (dsp.monitor.kicks.load() - before) + ")");
        }

        // Loop gilt nur für SYNC: MIDI mit Loop an läuft trotzdem genau einmal je Note
        {
            KickDuckDsp dsp;
            dsp.prepare (sr, block, 2);
            Settings s;
            s.trigger = KickDuckDsp::triggerMidi;
            s.loop = true;
            auto x = constant (3 * beat, 0.5f);
            run (dsp, x, nullptr, s, false, { 1000 });
            r.check (x.getSample (0, 1000 + 48) < 0.01f && x.getSample (0, 1000 + beat + 500) > 0.499f && x.getSample (0, 3 * beat - 1) > 0.499f
                         && dsp.monitor.kicks.load() == 1,
                     "MIDI mit Loop an: ein Durchlauf je Note (Loop wirkt nur bei SYNC)");
        }

        // SYNC: zweites Viertel beginnt bei 24000
        {
            KickDuckDsp dsp;
            dsp.prepare (sr, block, 2);
            Settings s;
            s.shapeIndex = 1;
            auto x = constant (2 * beat, 0.5f);
            run (dsp, x, nullptr, s, true);
            r.check (x.getSample (0, beat - 1) > 0.495f && x.getSample (0, beat + 48) < 0.01f, "SYNC: neuer Durchlauf genau auf dem Viertel (Sample 24000)");
        }

        // SYNC ohne Loop: nur einmal pro Takt
        {
            KickDuckDsp dsp;
            dsp.prepare (sr, block, 2);
            Settings s;
            s.loop = false;
            auto x = constant (8 * beat, 0.5f);
            run (dsp, x, nullptr, s, true);
            r.check (x.getSample (0, 4 * beat + 100) < 0.02f && x.getSample (0, 5 * beat + 100) > 0.499f && x.getSample (0, 6 * beat + 100) > 0.499f,
                     "SYNC ohne Loop: Kurve nur auf der Eins jedes Takts");
        }
    }

    //--- keine Knackser ---------------------------------------------------------------------------
    {
        KickDuckDsp dsp;
        dsp.prepare (sr, block, 2);
        Settings s;
        float worst = 0.0f;
        for (int shapeIndex = 0; shapeIndex < kickduck::numShapes; ++shapeIndex)
        {
            s.shapeIndex = shapeIndex;
            s.rate = 0;
            auto x = constant (2 * beat, 0.5f);
            run (dsp, x, nullptr, s, true);
            worst = juce::jmax (worst, pbtest::maxStep (x));
        }
        r.check (worst <= 0.5f / 48.0f + 1.0e-4f, "alle 16 Kurven: Absenkung höchstens in 1 ms Rampe (größter Sprung " + pbtest::fmt (worst, 4) + ")");
    }

    //--- Band -----------------------------------------------------------------------------------
    {
        auto bandTest = [&] (bool listen, float& lowDuck, float& highKeep)
        {
            KickDuckDsp dsp;
            dsp.prepare (sr, block, 2);
            Settings s;
            s.trigger = KickDuckDsp::triggerMidi;
            s.shapeIndex = 7;   // Halten: die ersten 20 % ganz unten
            s.band = true;
            s.bandHz = 150.0f;
            s.listen = listen;
            auto lowIn = pbtest::sine (50.0, 2.0, sr, 0.4f);
            auto highIn = pbtest::sine (2000.0, 2.0, sr, 0.2f);
            Buffer x (2, lowIn.getNumSamples());
            for (int ch = 0; ch < 2; ++ch)
            {
                x.copyFrom (ch, 0, lowIn, ch, 0, x.getNumSamples());
                x.addFrom (ch, 0, highIn, ch, 0, x.getNumSamples());
            }
            run (dsp, x, nullptr, s, false, { 48000 });
            const int from = 48000 + 1000, len = 3600;   // in den ersten 20 % (4800 Samples) ganz unten
            lowDuck = pbtest::toDb (pbtest::magnitudeAt (x, 50.0, sr, 0, from, len) / 0.4f);
            highKeep = pbtest::toDb (pbtest::magnitudeAt (x, 2000.0, sr, 0, from, len) / 0.2f);
        };
        float low = 0, high = 0;
        bandTest (false, low, high);
        r.check (low < -20.0f && std::abs (high) < 0.5f, "Band 150 Hz: 50 Hz geduckt (" + pbtest::fmt (low, 1) + " dB), 2 kHz bleibt (" + pbtest::fmt (high, 2) + " dB)");
        bandTest (true, low, high);
        r.check (high < -30.0f, "Band abhören: nur das Band, 2 kHz weg (" + pbtest::fmt (high, 1) + " dB)");
    }

    //--- Latenz ---------------------------------------------------------------------------------
    for (bool autoPol : { false, true })
    {
        KickDuckDsp dsp;
        dsp.prepare (sr, block, 2);
        Settings s;
        s.autoPolarity = autoPol;
        s.trigger = KickDuckDsp::triggerMidi;   // ohne Note: kein Ducking
        auto warm = pbtest::silence (0.1, sr);
        run (dsp, warm, nullptr, s);             // Umschalten der Latenz abklingen lassen
        auto x = pbtest::impulse (4096, 100);
        run (dsp, x, nullptr, s);
        const int expected = autoPol ? 240 : 0;
        r.check (dsp.getLatencySamples() == expected && pbtest::indexOfPeak (x) == 100 + expected,
                 "Latenz gemeldet " + juce::String (dsp.getLatencySamples()) + " = gemessen " + juce::String (pbtest::indexOfPeak (x) - 100)
                 + (autoPol ? " (Auto-Polarität an)" : " (aus)"));
    }

    //--- Auto-Polarität ---------------------------------------------------------------------------
    {
        // minGain: geforderter Gewinn im Übergang (bei schon fast passendem 808 ist kaum mehr als +3 dB gesamt möglich)
        struct Case { const char* name; float polarity; double offsetMs; float minGain; };
        for (const auto& c : { Case { "808 verpolt", -1.0f, 0.0, 3.0f }, Case { "808 verpolt und 1,5 ms später", -1.0f, 1.5, 3.0f },
                                Case { "808 4 ms später", 1.0f, 4.0, 1.0f }, Case { "808 2 ms später", 1.0f, 2.0, 0.3f } })
        {
            constexpr int beats = 12;
            Buffer kick, bass;
            kickAndBass (beats, kick, bass, c.polarity, c.offsetMs);

            Settings s;
            s.trigger = KickDuckDsp::triggerAudio;
            s.shapeIndex = 2;   // Schnell: kurzer Überlapp mit dem Kick-Ausklang

            KickDuckDsp off;
            off.prepare (sr, block, 2);
            Buffer outOff;
            outOff.makeCopyOf (bass);
            run (off, outOff, &kick, s);

            s.autoPolarity = true;
            KickDuckDsp on;
            on.prepare (sr, block, 2);
            Buffer outOn;
            outOn.makeCopyOf (bass);
            run (on, outOn, &kick, s);

            const float dbOff = transitionDb (kick, outOff, off.getLatencySamples(), 6, beats - 1);
            const float dbOn = transitionDb (kick, outOn, on.getLatencySamples(), 6, beats - 1);
            r.check (dbOn > dbOff + c.minGain && dbOn > 0.5f,
                     juce::String (c.name) + ": Übergang ohne " + pbtest::fmt (dbOff, 1) + " dB, mit Auto-Polarität " + pbtest::fmt (dbOn, 1)
                     + " dB (Polarität " + juce::String (on.getAppliedPolarity()) + ", Versatz "
                     + pbtest::fmt ((float) (1000.0 * on.getAppliedShift() / sr), 2) + " ms)");

            // Umschalten ohne Knacks: größter Sprung im Ausgang nicht größer als im Bass selbst (plus Rampe)
            const float stepIn = pbtest::maxStep (bass), stepOut = pbtest::maxStep (outOn);
            r.check (stepOut <= stepIn * 1.5f + 0.002f, juce::String (c.name) + ": Korrektur ohne Sprung (größter Schritt " + pbtest::fmt (stepOut, 4)
                                                          + ", Bass selbst " + pbtest::fmt (stepIn, 4) + ")");
            r.check (on.monitor.polarityState.load() == KickDuckDsp::polCorrected, juce::String (c.name) + ": Anzeige meldet Korrektur");
        }

        // schon passend: nichts verändern
        {
            Buffer kick, bass;
            kickAndBass (10, kick, bass, 1.0f, 0.0);
            Settings s;
            s.trigger = KickDuckDsp::triggerAudio;
            s.shapeIndex = 2;
            s.autoPolarity = true;
            KickDuckDsp dsp;
            dsp.prepare (sr, block, 2);
            Buffer out;
            out.makeCopyOf (bass);
            run (dsp, out, &kick, s);
            r.check (dsp.getAppliedPolarity() == 1 && dsp.getAppliedShift() == 0 && dsp.monitor.polarityState.load() == KickDuckDsp::polInPhase,
                     "808 passt schon: keine Korrektur, Anzeige \"in Phase\"");
        }

        // ohne Sidechain: keine Korrektur, Anzeige sagt es
        {
            Settings s;
            s.autoPolarity = true;
            KickDuckDsp dsp;
            dsp.prepare (sr, block, 2);
            auto x = pbtest::sine (55.0, 1.0, sr, 0.5f);
            run (dsp, x, nullptr, s, true);
            r.check (dsp.getAppliedPolarity() == 1 && dsp.monitor.polarityState.load() == KickDuckDsp::polNoSidechain,
                     "ohne Sidechain: keine Korrektur, Anzeige \"kein Sidechain\"");
        }
    }

    //--- Kick und 808 erkennen (AUDIO) ---------------------------------------------------------------
    {
        constexpr int beats = 4;
        Buffer kick, bass, hat;
        kickBassHat (beats, kick, bass, hat);

        // Kick am Sidechain, 808 am Eingang: 4 Kicks lösen aus, 4 808-Noten erkannt
        {
            KickDuckDsp dsp;
            dsp.prepare (sr, block, 2);
            Settings s;
            s.trigger = KickDuckDsp::triggerAudio;
            Buffer x;
            x.makeCopyOf (bass);
            run (dsp, x, &kick, s);
            r.check (dsp.monitor.kicks.load() == beats && dsp.monitor.bassNotes.load() == beats,
                     "Sidechain: " + juce::String (dsp.monitor.kicks.load()) + " Kicks und " + juce::String (dsp.monitor.bassNotes.load())
                     + " 808-Noten erkannt (erwartet je " + juce::String (beats) + ")");
        }

        // ohne Sidechain, alles in einer Spur: nur die Kicks lösen aus, 808 und Hi-Hat nicht
        {
            KickDuckDsp dsp;
            dsp.prepare (sr, block, 2);
            Settings s;
            s.trigger = KickDuckDsp::triggerAudio;
            s.shapeIndex = 7;   // Halten: kurz ganz unten
            s.rate = 0;         // 1/8: Kurve vorbei, bevor die 808 kommt
            Buffer x;
            x.makeCopyOf (kick);
            for (int ch = 0; ch < 2; ++ch)
            {
                x.addFrom (ch, 0, bass, ch, 0, x.getNumSamples());
                x.addFrom (ch, 0, hat, ch, 0, x.getNumSamples());
            }
            Buffer in;
            in.makeCopyOf (x);
            run (dsp, x, nullptr, s);
            const auto& m = dsp.monitor;
            r.check (m.kicks.load() == beats && m.bassNotes.load() == beats && m.ignored.load() == beats / 2,
                     "ohne Sidechain: Kicks " + juce::String (m.kicks.load()) + ", 808-Noten " + juce::String (m.bassNotes.load())
                     + ", Hi-Hats ignoriert " + juce::String (m.ignored.load()) + " (erwartet 4 / 4 / 2)");
            r.check (m.kickSource.load() == KickDuckDsp::sourceInput, "ohne Sidechain: Anzeige meldet \"Eingang\" als Quelle");

            // Kick in Beat 2: Absenkung beginnt spätestens 3 ms + 1 ms nach dem Einsatz
            int dropAt = -1;
            for (int i = 2 * beat; i < 2 * beat + 2000; ++i)
                if (std::abs (x.getSample (0, i)) < 0.25f * std::abs (in.getSample (0, i)) && std::abs (in.getSample (0, i)) > 0.05f)
                {
                    dropAt = i - 2 * beat;
                    break;
                }
            r.check (dropAt >= 0 && dropAt <= 144 + 48, "ohne Sidechain: Kick erkannt, Absenkung nach " + juce::String (dropAt) + " Samples");

            // 808-Einsatz (200 ms nach der Kick) wird nicht geduckt
            const float g808 = pbtest::rms (x, 2 * beat + 9800, 2400) / juce::jmax (1.0e-6f, pbtest::rms (in, 2 * beat + 9800, 2400));
            r.check (g808 > 0.98f, "ohne Sidechain: 808-Einsatz löst nicht aus (Pegel " + pbtest::fmt (g808, 3) + ")");
        }
    }

    //--- Bild des Übergangs (Auto-Polarität) ------------------------------------------------------
    {
        Buffer kick, bass;
        kickAndBass (8, kick, bass, -1.0f, 0.0);
        Settings s;
        s.trigger = KickDuckDsp::triggerAudio;
        s.shapeIndex = 2;
        s.autoPolarity = true;
        KickDuckDsp dsp;
        dsp.prepare (sr, block, 2);
        Buffer out;
        out.makeCopyOf (bass);
        run (dsp, out, &kick, s);
        double before = 0.0, after = 0.0;
        for (int p = 0; p < KickDuckDsp::Monitor::scopePoints; ++p)
        {
            const double k = dsp.monitor.scopeKick[(size_t) p].load();
            const double a = dsp.monitor.scopeBassRaw[(size_t) p].load(), b = dsp.monitor.scopeBass[(size_t) p].load();
            before += (k + a) * (k + a);
            after += (k + b) * (k + b);
        }
        const float gainDb = (float) (10.0 * std::log10 ((after + 1.0e-12) / (before + 1.0e-12)));
        r.check (dsp.monitor.scopeValid.load() && gainDb > 3.0f,
                 "Bild des Übergangs: Summe Kick + 808 mit Korrektur " + pbtest::fmt (gainDb, 1) + " dB lauter als ohne");
    }

    //--- Verschmelzen: Kick-Ausklang geht nahtlos in die 808 über ---------------------------------------
    {
        constexpr int beats = 10;
        const int len = beats * beat;
        Buffer kick (2, len), bass (2, len);
        kick.clear();
        bass.clear();
        juce::Random rng (21);
        const std::array<double, 5> noteHz { 47.0, 41.2, 55.0, 61.7, 49.0 };
        for (int b = 0; b < beats; ++b)
        {
            const double bassPhase = rng.nextDouble() * juce::MathConstants<double>::twoPi;   // jede Note anders
            const double bassHz = noteHz[(size_t) (b % 5)];                                      // 808 spielt verschiedene Noten
            for (int i = 0; i < beat; ++i)
            {
                const double t = i / sr;
                const double ph = juce::MathConstants<double>::twoPi * (60.0 * t + 90.0 * 0.015 * (1.0 - std::exp (-t / 0.015)));
                const float k = 0.8f * (float) std::exp (-t / 0.1) * (float) std::sin (ph)
                              + 0.25f * (float) std::exp (-t / 0.0015) * (rng.nextFloat() * 2.0f - 1.0f);
                const float env = (float) juce::jmin (1.0, t / 0.002, (0.45 - t) / 0.03);
                const float bs = 0.5f * juce::jmax (0.0f, env) * (float) std::sin (juce::MathConstants<double>::twoPi * bassHz * t + bassPhase);
                for (int ch = 0; ch < 2; ++ch)
                {
                    kick.setSample (ch, b * beat + i, k);
                    bass.setSample (ch, b * beat + i, bs);
                }
            }
        }

        Settings s;
        s.trigger = KickDuckDsp::triggerAudio;
        s.loop = false;
        s.shapeIndex = 2;
        s.polarityMode = KickDuckDsp::modeMerge;

        // ohne: normales Ducking, Kick-Spur unverändert
        KickDuckDsp plain;
        plain.prepare (sr, block, 2);
        Buffer outPlain;
        outPlain.makeCopyOf (bass);
        run (plain, outPlain, &kick, s);

        // mit: Kick-Spur ohne Tiefen (Hochpass 500 Hz), Tiefen der Kick kommen aus dem Plugin
        s.autoPolarity = true;
        KickDuckDsp merged;
        merged.prepare (sr, block, 2);
        Buffer outMerged;
        outMerged.makeCopyOf (bass);
        run (merged, outMerged, &kick, s);
        const int lat = merged.getLatencySamples();

        juce::dsp::LinkwitzRileyFilter<float> hp;
        hp.setType (juce::dsp::LinkwitzRileyFilterType::highpass);
        hp.setCutoffFrequency (500.0f);
        hp.prepare ({ sr, (juce::uint32) len, 1 });
        std::vector<float> kickHigh ((size_t) len);
        for (int i = 0; i < len; ++i)
            kickHigh[(size_t) i] = hp.processSample (0, kick.getSample (0, i));

        // Gesamtsignal am Ausgang (Kick-Spur + Plugin), in Kick-Zeit
        std::vector<float> totalPlain ((size_t) len), totalMerged ((size_t) len, 0.0f), kickOnly ((size_t) len), bassOnly ((size_t) len);
        for (int i = 0; i < len; ++i)
        {
            totalPlain[(size_t) i] = kick.getSample (0, i) + outPlain.getSample (0, i);
            if (i + lat < len)
                totalMerged[(size_t) i] = kickHigh[(size_t) i] + outMerged.getSample (0, i + lat);
            kickOnly[(size_t) i] = kick.getSample (0, i);
            bassOnly[(size_t) i] = outPlain.getSample (0, i);
        }

        auto envelope = [&] (const std::vector<float>& x)
        {
            const int w = 480;   // 10 ms
            std::vector<double> sum (x.size() + 1, 0.0);
            for (size_t i = 0; i < x.size(); ++i)
                sum[i + 1] = sum[i] + (double) x[i] * x[i];
            std::vector<float> e (x.size(), 0.0f);
            for (int i = 0; i < (int) x.size(); ++i)
            {
                const int a = juce::jmax (0, i - w / 2), b = juce::jmin ((int) x.size(), i + w / 2);
                e[(size_t) i] = (float) std::sqrt (2.0 * (sum[(size_t) b] - sum[(size_t) a]) / juce::jmax (1, b - a));
            }
            return e;
        };
        const auto eKick = envelope (kickOnly), eBass = envelope (bassOnly);
        const auto ePlain = envelope (totalPlain), eMerged = envelope (totalMerged);

        // Loch: tiefster Pegel des Gesamtsignals gegen das Lautere von Kick und geduckter 808 (dB, 0 = kein Loch).
        // Periodensprung: größte Änderung der Wellenlänge zwischen zwei Wellen (enthält auch gewolltes Gleiten).
        // Knick: plötzliche Richtungsänderung der Wellenlänge (2. Differenz) - ein gleichmäßiges Gleiten hat keinen.
        float holePlain = 0.0f, holeMerged = 0.0f, knickPlain = 0.0f, knickMerged = 0.0f, stepPlain = 0.0f, stepMerged = 0.0f;
        for (int b = 2; b < beats - 1; ++b)
        {
            const int from = b * beat + (int) (0.03 * sr), to = b * beat + (int) (0.40 * sr);
            for (int i = from; i < to; ++i)
            {
                const float ref = juce::jmax (eKick[(size_t) i], eBass[(size_t) i]);
                if (ref < 0.05f)
                    continue;
                holePlain = juce::jmin (holePlain, pbtest::toDb (ePlain[(size_t) i] / ref));
                holeMerged = juce::jmin (holeMerged, pbtest::toDb (eMerged[(size_t) i] / ref));
            }
            auto periods = [&] (const std::vector<float>& x, float& step, float& bend)
            {
                std::vector<double> p;
                double last = -1.0;
                for (int i = from + 1; i < to; ++i)
                    if (x[(size_t) i - 1] < 0.0f && x[(size_t) i] >= 0.0f)
                    {
                        const double c = i - 1 + x[(size_t) i - 1] / (x[(size_t) i - 1] - x[(size_t) i]);
                        if (last >= 0.0)
                            p.push_back (c - last);
                        last = c;
                    }
                for (size_t k = 1; k < p.size(); ++k)
                    step = juce::jmax (step, (float) std::abs (p[k] / p[k - 1] - 1.0));
                for (size_t k = 2; k < p.size(); ++k)
                    bend = juce::jmax (bend, (float) (std::abs (p[k] - 2.0 * p[k - 1] + p[k - 2]) / p[k - 1]));
            };
            periods (totalPlain, stepPlain, knickPlain);
            periods (totalMerged, stepMerged, knickMerged);
        }

        // Die 808 bleibt unverändert: nach der Übergabe ist der Ausgang genau die geduckte 808 wie ohne Verschmelzen
        double diff = 0.0, ref808 = 0.0;
        for (int b = 2; b < beats - 1; ++b)
            for (int i = b * beat + (int) (0.2 * sr); i < b * beat + (int) (0.44 * sr); ++i)
            {
                const double a = outPlain.getSample (0, i), d = outMerged.getSample (0, i + lat) - a;
                diff += d * d;
                ref808 += a * a;
            }
        const float identityDb = pbtest::toDb ((float) std::sqrt (diff / juce::jmax (1.0e-12, ref808)));
        r.check (identityDb < -60.0f, "Verschmelzen: 808 nach der Übergabe unverändert (Abweichung " + pbtest::fmt (identityDb, 0) + " dB)");

        const auto& m = merged.monitor;
        r.check (lat == 3840, "Verschmelzen: Latenz 80 ms gemeldet (" + juce::String (lat) + ")");
        r.check (m.merges.load() >= beats - 1 && m.mergeValid.load(),
                 "Verschmelzen: " + juce::String (m.merges.load()) + " Übergaben geplant (" + juce::String (beats) + " Kicks), Bild vorhanden");
        r.check (holeMerged > -3.0f && holeMerged > holePlain + 6.0f,
                 "Verschmelzen: tiefstes Loch im Übergang " + pbtest::fmt (holeMerged, 1) + " dB (ohne " + pbtest::fmt (holePlain, 1) + " dB)");
        r.check (knickMerged < 0.25f && knickMerged < 0.5f * knickPlain,
                 "Verschmelzen: größter Knick " + juce::String (juce::roundToInt (100.0f * knickMerged)) + " % (ohne " + juce::String (juce::roundToInt (100.0f * knickPlain))
                 + " %), größter Periodensprung inkl. Gleiten " + juce::String (juce::roundToInt (100.0f * stepMerged)) + " % (ohne "
                 + juce::String (juce::roundToInt (100.0f * stepPlain)) + " %)");
        const float stepIn = pbtest::maxStep (kick) + pbtest::maxStep (bass), stepOut = pbtest::maxStep (outMerged);
        r.check (stepOut <= stepIn, "Verschmelzen: kein Knacks (größter Schritt " + pbtest::fmt (stepOut, 4) + ", Eingänge " + pbtest::fmt (stepIn, 4) + ")");
        r.check (std::abs (m.mergeBassHz.load() - (float) noteHz[(size_t) ((beats - 1) % 5)]) < 1.5f,
                 "Verschmelzen: 808-Tonhöhe erkannt (" + pbtest::fmt (m.mergeBassHz.load(), 1) + " Hz, echt " + pbtest::fmt ((float) noteHz[(size_t) ((beats - 1) % 5)], 1) + "), Kick-Ausklang "
                 + pbtest::fmt (m.mergeKickHz.load(), 1) + " Hz");

        // Ergebnis-Ansicht: letzter Durchlauf aufgenommen, Übergabepunkt markiert, Kick + 808 = was herauskommt
        KickDuckDsp::Capture cap;
        const bool got = merged.getCapture (cap);
        r.check (got && cap.length == (int) (0.5 * sr) && cap.transition > (int) (0.05 * sr) && cap.transition < (int) (0.3 * sr),
                 "Ergebnis-Ansicht: Durchlauf aufgenommen (" + juce::String (cap.length) + " Samples), Übergabe bei "
                 + pbtest::fmt (1000.0f * (float) cap.transition / (float) sr, 1) + " ms");
    }

    //--- Eigene Kurve ---------------------------------------------------------------------------------
    {
        kickduck::Curve c;
        c.n = 3;
        c.p[0] = { 0.0f, 0.0f, 0.0f };
        c.p[1] = { 0.5f, 1.0f, 0.0f };
        c.p[2] = { 1.0f, 1.0f, 0.0f };
        const float mid = kickduck::evalCurve (c, 0.25f), flat = kickduck::evalCurve (c, 0.75f);
        c.p[0].bend = 0.5f;
        const float bent = kickduck::evalCurve (c, 0.25f);
        c.p[0].bend = -0.5f;
        const float bentUp = kickduck::evalCurve (c, 0.25f);
        r.check (pbtest::near (mid, 0.5f, 1.0e-4f) && pbtest::near (flat, 1.0f, 1.0e-4f) && bent < 0.4f && bentUp > 0.6f,
                 "Eigene Kurve: Punkte und Biegung (gerade " + pbtest::fmt (mid, 3) + ", gebogen " + pbtest::fmt (bent, 3) + " / " + pbtest::fmt (bentUp, 3) + ")");

        bool presetsOk = true;
        for (int k = 0; k < kickduck::numShapes; ++k)
        {
            const auto pc = kickduck::presetAsCurve (k);
            for (int i = 0; i < kickduck::maxCurvePoints; ++i)
                presetsOk = presetsOk && pbtest::near (pc.p[(size_t) i].y, kickduck::shape (k, pc.p[(size_t) i].x), 1.0e-5f);
        }
        r.check (presetsOk && pbtest::near (kickduck::evalCurve (kickduck::presetAsCurve (1), 0.3f), 0.3f, 1.0e-4f),
                 "Eigene Kurve: Vorlagen als Startpunkt übernommen (8 Punkte)");

        // im DSP: MIDI-Note bei 1000, gerade Kurve -> bei einem Achtel Durchlauf (1/4 von 24000) halber Pegel
        c.p[0].bend = 0.0f;
        KickDuckDsp dsp;
        dsp.prepare (sr, block, 2);
        Settings s;
        s.trigger = KickDuckDsp::triggerMidi;
        s.shapeIndex = kickduck::customShape;
        s.custom = c;
        auto x = constant (2 * beat, 0.5f);
        run (dsp, x, nullptr, s, false, { 1000 });
        const float g = x.getSample (0, 1000 + beat / 4) / 0.5f;
        r.check (pbtest::near (g, 0.5f, 0.01f), "Eigene Kurve im DSP: Pegel nach 1/4 des Durchlaufs " + pbtest::fmt (g, 3) + " (erwartet 0,5)");

        // Wellenform in der Anzeige: vorzeichenbehaftet (kleinster Wert negativ, größter positiv)
        KickDuckDsp wave;
        wave.prepare (sr, block, 2);
        Settings ws;
        ws.trigger = KickDuckDsp::triggerMidi;
        auto sine = pbtest::sine (55.0, 1.0, sr, 0.5f);
        run (wave, sine, nullptr, ws, false, { 100 });
        float lo = 0.0f, hi = 0.0f;
        for (int b = 0; b < KickDuckDsp::Monitor::bins - 1; ++b)
        {
            lo = juce::jmin (lo, wave.monitor.inMin[(size_t) b].load());
            hi = juce::jmax (hi, wave.monitor.inMax[(size_t) b].load());
        }
        KickDuckDsp::Capture cap;
        const bool got = wave.getCapture (cap);
        r.check (lo < -0.45f && hi > 0.45f && got && std::abs (cap.bass[200] - sine.getSample (0, 300)) < 1.0e-5f,
                 "Wellenform hinter der Kurve: echtes Signal (" + pbtest::fmt (lo, 2) + " .. " + pbtest::fmt (hi, 2) + "), Aufnahme = Ausgang");
    }

    return r.finish();
}
