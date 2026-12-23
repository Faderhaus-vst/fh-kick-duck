#include "PbPlugin.h"
#include "KickDuckDsp.h"
#include "FhPro.h"
#include "FhSmooth.h"

using namespace juce;

namespace
{
    const StringArray rateNames { "1/8", "1/4", "1/2", "1/1" };
    const StringArray triggerNames { "Sync", "MIDI", "Audio" };

    /** Kurvenformen als Wörterbuch-Schlüssel (Reihenfolge = gespeicherter Index, wie kickduck::shape). */
    const StringArray shapeKeys { "choice.shape.soft", "choice.shape.linear", "choice.shape.fast", "choice.shape.veryFast",
                                  "choice.shape.slow", "choice.shape.verySlow", "choice.shape.late", "choice.shape.hold",
                                  "choice.shape.step", "choice.shape.edge", "choice.shape.breathe", "choice.shape.pump",
                                  "choice.shape.double", "choice.shape.wave", "choice.shape.peak", "choice.shape.reverse",
                                  "choice.shape.custom" };   // Index 16 = eigene Kurve (kickduck::customShape)
    constexpr int numChoices = kickduck::numShapes + 1;

    /** Parameter-IDs der eigenen Kurve: Punkt k (1..8) x/y/Biegung. */
    String curveId (int k, char what) { return "c" + String (k) + String::charToString ((juce_wchar) what); }

    /** Abgriff für die Band-Anzeige: der Audio-Thread schreibt Mono-Samples in einen Ring (ohne Sperren), die Anzeige
        liest im 30-Hz-Takt die letzten 8192 und rechnet dort die FFT. Ein zerrissener Block stört nur ein Bild. */
    class SpectrumTap
    {
    public:
        static constexpr int fftOrder = 13, fftSize = 1 << fftOrder, size = 2 * fftSize;

        void push (const AudioBuffer<float>& b, int numChannels) noexcept
        {
            const int n = b.getNumSamples(), chans = jmin (2, numChannels, b.getNumChannels());
            if (chans <= 0)
                return;
            int w = write.load (std::memory_order_relaxed);
            for (int i = 0; i < n; ++i)
            {
                float v = 0.0f;
                for (int c = 0; c < chans; ++c)
                    v += b.getSample (c, i);
                ring[(size_t) w] = v / (float) chans;
                w = (w + 1) & (size - 1);
            }
            write.store (w, std::memory_order_release);
        }

        /** Die letzten fftSize Samples (älteste zuerst). */
        void latest (float* out) const noexcept
        {
            const int w = write.load (std::memory_order_acquire);
            for (int i = 0; i < fftSize; ++i)
                out[i] = ring[(size_t) ((w - fftSize + i + size) & (size - 1))];
        }

        std::atomic<double> sampleRate { 48000.0 };

    private:
        std::array<float, size> ring {};
        std::atomic<int> write { 0 };
    };
}

/** FH Kick Duck: Sidechain-Ducker mit 16 Kurven, Takt 1/8..1/1, Auslöser Sync/MIDI/Audio, Band-Modus und
    Auto-Polarität (Kick am Sidechain, Bass/808 am Eingang: tiefe Wellen passen im Übergang zusammen). */
class KickDuckProcessor : public pb::Processor
{
public:
    KickDuckProcessor() : pb::Processor (createLayout())
    {
        // zweiter Eingang als Sidechain (das Kit legt nur Haupt-Ein/Ausgang an)
        addingSidechain = true;
        addBus (true);
        addingSidechain = false;
    }

    static pb::Layout createLayout()
    {
        pb::Layout layout;
        layout.add (pb::percentParam ("mix", "param.mix", 1.0f));
        layout.add (pb::choiceParam ("rate", "param.rate", rateNames, 1));
        layout.add (pb::choiceParam ("trigger", "param.trigger", triggerNames, 0));
        layout.add (pb::boolParam ("loop", "param.loop", true));
        layout.add (pb::choiceParam ("shape", "param.shape", shapeKeys, 0));
        layout.add (pb::floatParam ("shift", "param.shift", -50.0f, 50.0f, 0.0f, "%", 0.0f, 0));
        layout.add (pb::boolParam ("band", "param.band", false));
        layout.add (pb::hzParam ("bandHz", "param.bandHz", 30.0f, 500.0f, 120.0f));
        layout.add (pb::boolParam ("listen", "param.listen", false));
        layout.add (pb::boolParam ("autopol", "param.autopol", false));
        layout.add (pb::choiceParam ("polMode", "param.polMode", { "choice.polMode.align", "choice.polMode.merge" }, 1));

        // Eigene Kurve: als Parameter, damit sie in Presets und im Projekt gespeichert wird (Kit lädt Presets über Parameter)
        layout.add (pb::floatParam ("cpts", "param.cpts", 2.0f, (float) kickduck::maxCurvePoints, 3.0f, {}, 0.0f, 0));
        const std::array<kickduck::CurvePoint, 3> start { { { 0.0f, 0.0f, -0.55f }, { 0.4f, 0.88f, 0.0f }, { 1.0f, 1.0f, 0.0f } } };
        for (int k = 1; k <= kickduck::maxCurvePoints; ++k)
        {
            const auto def = k <= 3 ? start[(size_t) k - 1] : kickduck::CurvePoint { (float) (k - 1) / 7.0f, 1.0f, 0.0f };
            layout.add (pb::floatParam (curveId (k, 'x'), "param." + curveId (k, 'x'), 0.0f, 1.0f, def.x, {}, 0.0f, 3));
            layout.add (pb::floatParam (curveId (k, 'y'), "param." + curveId (k, 'y'), 0.0f, 1.0f, def.y, {}, 0.0f, 3));
            layout.add (pb::floatParam (curveId (k, 'b'), "param." + curveId (k, 'b'), -1.0f, 1.0f, def.bend, {}, 0.0f, 3));
        }
        return layout;
    }

    StringArray getEditorParameters() const override { return {}; }   // eigener Editor (createEditor)
    // Akzent der Profi-Linie (eigener Ton, siehe kdui::accent)
    Colour getPluginColour() const override { return Colour (0xff8cc3fe); }
    AudioProcessorEditor* createEditor() override;
    bool acceptsMidi() const override { return true; }

    /** Werks-Presets: Mix in %, Takt 0..3 (1/8, 1/4, 1/2, 1/1), Auslöser 0..2 (Sync, MIDI, Audio), Kurve 0..15.
        Kategorie und Name sind Schlüssel (bisherige deutsche Namen, im Projekt gespeichert - nie ändern). */
    std::vector<pb::Preset> getFactoryPresets() const override
    {
        return {
            { "Bass", "Sanft pumpen",            { { "mix", 55 }, { "shape", 0 } } },
            { "Bass", "Klassisch Viertel",       { { "mix", 85 }, { "shape", 2 } } },
            { "Bass", "Tief und hart",           { { "mix", 100 }, { "shape", 7 } } },

            { "Band", "Nur Sub ducken",          { { "mix", 100 }, { "shape", 2 }, { "band", 1 }, { "bandHz", 90 } } },
            { "Band", "Bass unter 150 Hz",       { { "mix", 90 }, { "shape", 0 }, { "band", 1 }, { "bandHz", 150 } } },
            { "Band", "Kick-Platz im Mix",       { { "mix", 70 }, { "shape", 3 }, { "band", 1 }, { "bandHz", 220 } } },

            { "Sidechain", "Kick am Sidechain",  { { "trigger", 2 }, { "loop", 0 }, { "mix", 90 }, { "shape", 2 } } },
            { "Sidechain", "Kick + 808 Auto-Polarität", { { "trigger", 2 }, { "loop", 0 }, { "mix", 80 }, { "shape", 3 }, { "autopol", 1 } } },
            { "Sidechain", "MIDI-Kick",          { { "trigger", 1 }, { "loop", 0 }, { "mix", 90 }, { "shape", 2 } } },

            { "Rhythmus", "Achtel-Pumpe",        { { "rate", 0 }, { "mix", 80 }, { "shape", 0 } } },
            { "Rhythmus", "Halbe atmen",         { { "rate", 2 }, { "mix", 70 }, { "shape", 10 } } },
            { "Rhythmus", "Ganzer Takt Swell",   { { "rate", 3 }, { "mix", 100 }, { "shape", 5 } } },
            { "Rhythmus", "Umgekehrt",           { { "mix", 75 }, { "shape", 15 } } },
        };
    }

    //--- Sidechain-Bus ---------------------------------------------------------------
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override
    {
        const auto& out = layouts.getMainOutputChannelSet();
        if (! (out == AudioChannelSet::mono() || out == AudioChannelSet::stereo()) || layouts.getMainInputChannelSet() != out)
            return false;
        if (layouts.inputBuses.size() > 1)
        {
            const auto& sc = layouts.inputBuses.getReference (1);
            if (! (sc.isDisabled() || sc == AudioChannelSet::mono() || sc == AudioChannelSet::stereo()))
                return false;
        }
        return true;
    }

    bool canAddBus (bool isInput) const override    { return isInput && addingSidechain; }
    bool canRemoveBus (bool) const override         { return false; }

    bool canApplyBusCountChange (bool isInput, bool isAdding, BusProperties& props) override
    {
        if (! (isInput && isAdding && addingSidechain))
            return false;
        props.busName = "Sidechain";
        props.defaultLayout = AudioChannelSet::stereo();
        props.isActivatedByDefault = true;
        return true;
    }

    void processBlock (AudioBuffer<float>& buffer, MidiBuffer& midi) override
    {
        // Sidechain-Kanäle und MIDI merken, dem Kit nur den Hauptbus geben (es löscht sonst alles über Kanal 2)
        const int n = buffer.getNumSamples();
        sidechain = nullptr;
        if (getBusCount (true) > 1)
            if (auto* bus = getBus (true, 1); bus != nullptr && bus->isEnabled() && bus->getNumberOfChannels() > 0)
            {
                const int first = bus->getChannelIndexInProcessBlockBuffer (0);
                const int count = jmin (2, bus->getNumberOfChannels(), buffer.getNumChannels() - first);
                if (count > 0)
                {
                    sidechainView.setDataToReferTo (buffer.getArrayOfWritePointers() + first, count, n);
                    sidechain = &sidechainView;
                }
            }

        midiIn = &midi;
        const int mainChannels = jmax (getMainBusNumInputChannels(), getMainBusNumOutputChannels());
        AudioBuffer<float> main (buffer.getArrayOfWritePointers(), jmin (mainChannels, buffer.getNumChannels()), n);
        pb::Processor::processBlock (main, midi);
        sidechain = nullptr;
        midiIn = nullptr;
        midi.clear();   // Effekt: keine Noten weitergeben
    }
    using pb::Processor::processBlock;

    //--- DSP --------------------------------------------------------------------------
    void prepareDsp (double newSampleRate, int maxBlockSize, int numChannels) override
    {
        dsp.prepare (newSampleRate, maxBlockSize, numChannels);
        trackTap.sampleRate = newSampleRate;
        sidechainTap.sampleRate = newSampleRate;
        setDspLatency (KickDuckDsp::latencyFor (param ("autopol") > 0.5f, newSampleRate, roundToInt (param ("polMode"))));
    }

    void resetDsp() override { dsp.reset(); }

    void processDsp (AudioBuffer<float>& buffer) override
    {
        const auto t = transport();
        transportPlaying = t.playing;
        feedTaps (buffer, sidechain);
        dsp.process (buffer, sidechain, midiIn, settings(), t);
        setDspLatency (dsp.getLatencySamples());
    }

    KickDuckDsp::Settings settings() const
    {
        KickDuckDsp::Settings s;
        s.depth = param ("mix");
        s.rate = jlimit (0, kickduck::numRates - 1, roundToInt (param ("rate")));
        s.trigger = jlimit (0, 2, roundToInt (param ("trigger")));
        s.loop = param ("loop") > 0.5f;
        s.shapeIndex = jlimit (0, kickduck::customShape, roundToInt (param ("shape")));
        s.custom = customCurve();
        s.shift = param ("shift") / 100.0f;
        s.band = param ("band") > 0.5f;
        s.bandHz = param ("bandHz");
        s.listen = param ("listen") > 0.5f;
        s.autoPolarity = param ("autopol") > 0.5f;
        s.polarityMode = jlimit (0, 1, roundToInt (param ("polMode")));
        return s;
    }

    /** Eigene Kurve aus den Parametern (x aufsteigend, erster Punkt bei 0, letzter bei 1). */
    kickduck::Curve customCurve() const
    {
        kickduck::Curve c;
        c.n = jlimit (2, kickduck::maxCurvePoints, roundToInt (param ("cpts")));
        float lastX = 0.0f;
        for (int i = 0; i < c.n; ++i)
        {
            auto& p = c.p[(size_t) i];
            p.x = i == 0 ? 0.0f : (i == c.n - 1 ? 1.0f : jlimit (lastX, 1.0f, param (curveId (i + 1, 'x'))));
            p.y = jlimit (0.0f, 1.0f, param (curveId (i + 1, 'y')));
            p.bend = jlimit (-1.0f, 1.0f, param (curveId (i + 1, 'b')));
            lastX = p.x;
        }
        return c;
    }

    /** Eigene Kurve in die Parameter schreiben (nur geänderte Werte). */
    void writeCurve (const kickduck::Curve& c)
    {
        auto set = [this] (const String& id, float v) { if (std::abs (param (id) - v) > 1.0e-4f) setFromUi (id, v); };
        set ("cpts", (float) c.n);
        for (int i = 0; i < c.n; ++i)
        {
            set (curveId (i + 1, 'x'), c.p[(size_t) i].x);
            set (curveId (i + 1, 'y'), c.p[(size_t) i].y);
            set (curveId (i + 1, 'b'), c.p[(size_t) i].bend);
        }
    }

    //--- Bearbeitete Vorlagen -----------------------------------------------------------
    // Alle 16 Vorlagen sind in der Anzeige bearbeitbar. Die Bearbeitung landet in der eigenen Kurve (c1..c8, cpts) und
    // die Form wird "Eigene"; welche Vorlage sie abwandelt, steht in der Biegung des LETZTEN Punkts (die wirkt nicht,
    // weil danach kein Abschnitt folgt): 0 = rein eigene Kurve (auch alle alten Projekte), (k + 1) / 32 = Vorlage k.
    // So reist die Zuordnung mit Projekt und Preset mit, ohne neuen Host-Parameter.

    static float baseMark (int base)   { return base >= 0 ? (float) (base + 1) / 32.0f : 0.0f; }

    /** Vorlage, von der die eigene Kurve abstammt (-1 = rein eigene Kurve). */
    int customBase() const
    {
        const auto c = customCurve();
        const int k = roundToInt (c.p[(size_t) c.n - 1].bend * 32.0f) - 1;
        return k >= 0 && k < kickduck::numShapes ? k : -1;
    }

    /** Eigene Kurve schreiben und ihre Herkunft vermerken. */
    void writeCurveWithBase (kickduck::Curve c, int base)
    {
        c.p[(size_t) c.n - 1].bend = baseMark (base);
        writeCurve (c);
    }

    /** Vorlage als bearbeitbare Kurve: 8 Punkte, je Abschnitt die Biegung, die der Vorlage am nächsten kommt. */
    static kickduck::Curve templateCurve (int shapeIndex)
    {
        auto c = kickduck::presetAsCurve (shapeIndex);
        for (int i = 0; i < c.n - 1; ++i)
        {
            kickduck::Curve seg;
            seg.n = 2;
            seg.p[0] = c.p[(size_t) i];
            seg.p[1] = c.p[(size_t) i + 1];
            float best = 0.0f, bestErr = 1.0e9f;
            for (int k = -20; k <= 20; ++k)
            {
                seg.p[0].bend = (float) k / 20.0f;
                float err = 0.0f;
                for (int j = 1; j < 16; ++j)
                {
                    const float x = seg.p[0].x + (seg.p[1].x - seg.p[0].x) * (float) j / 16.0f;
                    const float d = kickduck::evalCurve (seg, x) - kickduck::shape (shapeIndex, x);
                    err += d * d;
                }
                if (err < bestErr - 1.0e-7f) { bestErr = err; best = seg.p[0].bend; }
            }
            c.p[(size_t) i].bend = best;
        }
        return c;
    }

    /** Startkurve einer leeren eigenen Kurve (wie die Parameter-Standardwerte). */
    static kickduck::Curve defaultCustomCurve()
    {
        kickduck::Curve c;
        c.n = 3;
        c.p[0] = { 0.0f, 0.0f, -0.55f };
        c.p[1] = { 0.4f, 0.88f, 0.0f };
        c.p[2] = { 1.0f, 1.0f, 0.0f };
        return c;
    }

    /** Parameter aus der Oberfläche setzen (Anzeige-Einheit), mit Geste für die Automation. */
    void setFromUi (const String& id, float value)
    {
        if (auto* p = params.getParameter (id))
        {
            p->beginChangeGesture();
            p->setValueNotifyingHost (p->convertTo0to1 (value));
            p->endChangeGesture();
        }
    }

    /** Editor-Bild ohne Host (PB_DEMO=1): echter DSP-Lauf mit Kick am Sidechain und verpoltem 808. */
    void runDemo()
    {
        setFromUi ("trigger", 2.0f);
        setFromUi ("loop", 0.0f);
        setFromUi ("mix", 0.79f);   // intern 0..1
        setFromUi ("shape", 2.0f);
        setFromUi ("autopol", 1.0f);
        setFromUi ("band", 1.0f);
        setFromUi ("bandHz", 140.0f);
        setFromUi ("polMode", 1.0f);
        if (SystemStats::getEnvironmentVariable ("PB_DEMO_EDITED", {}).isNotEmpty())
        {
            // Bild einer bearbeiteten Vorlage: "Schnell" mit angehobenem dritten Punkt
            auto c = templateCurve (2);
            c.p[2].y = jmin (1.0f, c.p[2].y + 0.05f);
            c.p[3].y = 0.55f;
            c.p[3].bend = 0.6f;
            writeCurveWithBase (c, 2);
            setFromUi ("shape", (float) kickduck::customShape);
        }
        else if (SystemStats::getEnvironmentVariable ("PB_DEMO_CUSTOM", {}).isNotEmpty())
        {
            // Bild der eigenen Kurve: 4 Punkte mit Biegungen
            kickduck::Curve c;
            c.n = 4;
            c.p[0] = { 0.0f, 0.0f, -0.6f };
            c.p[1] = { 0.3f, 0.7f, 0.5f };
            c.p[2] = { 0.62f, 0.78f, -0.4f };
            c.p[3] = { 1.0f, 1.0f, 0.0f };
            writeCurve (c);
            setFromUi ("shape", (float) kickduck::customShape);
        }
        setDspLatency (KickDuckDsp::latencyFor (true, 48000.0, KickDuckDsp::modeMerge));
        constexpr double sr = 48000.0;
        constexpr int beat = 24000, beats = 9, block = 480;
        dsp.prepare (sr, block, 2);
        AudioBuffer<float> main (2, block), sc (2, block);
        auto phaseAt = [] (double t) { return MathConstants<double>::twoPi * (55.0 * t + 95.0 * 0.015 * (1.0 - std::exp (-t / 0.015))); };
        Random rng (3);
        for (int pos = 0; pos < beats * beat - beat / 3; pos += block)
        {
            for (int i = 0; i < block; ++i)
            {
                const double t = ((pos + i) % beat) / sr;
                const float k = 0.85f * (float) std::exp (-t / 0.11) * (float) std::sin (phaseAt (t)) + 0.02f * (rng.nextFloat() - 0.5f) * (float) std::exp (-t / 0.01);
                const float b = -0.55f * (float) std::sin (phaseAt (t) * 1.0) * (float) jlimit (0.0, 1.0, (0.47 - t) / 0.03)
                              + 0.12f * (float) std::sin (3.0 * phaseAt (t)) * (float) std::exp (-t / 0.3);
                for (int ch = 0; ch < 2; ++ch)
                {
                    sc.setSample (ch, i, k);
                    main.setSample (ch, i, b);
                }
            }
            feedTaps (main, &sc);
            dsp.process (main, &sc, nullptr, settings(), {});
        }
        if (SystemStats::getEnvironmentVariable ("PB_DEMO_BANDOFF", {}).isNotEmpty())
            setFromUi ("band", 0.0f);
    }

    /** Spur (vor dem Ducken) und Sidechain für die Band-Anzeige abgreifen. */
    void feedTaps (const AudioBuffer<float>& main, const AudioBuffer<float>* sc) noexcept
    {
        trackTap.push (main, main.getNumChannels());
        if (sc != nullptr)
            sidechainTap.push (*sc, sc->getNumChannels());
    }

    KickDuckDsp dsp;
    SpectrumTap trackTap, sidechainTap;
    std::atomic<bool> transportPlaying { false };

private:
    KickDuckDsp::Transport transport()
    {
        KickDuckDsp::Transport t;
        if (auto* head = getPlayHead())
            if (auto pos = head->getPosition())
            {
                if (auto bpm = pos->getBpm())
                    t.bpm = *bpm;
                if (auto sig = pos->getTimeSignature(); sig.hasValue() && sig->denominator > 0)
                    t.barBeats = 4.0 * sig->numerator / sig->denominator;
                if (auto ppq = pos->getPpqPosition(); ppq.hasValue() && pos->getIsPlaying())
                {
                    t.playing = true;
                    t.ppq = *ppq;
                    if (auto bar = pos->getPpqPositionOfLastBarStart())
                        t.barStartPpq = *bar;
                    else
                        t.barStartPpq = std::floor (*ppq / t.barBeats) * t.barBeats;
                }
            }
        return t;
    }

    bool addingSidechain = false;
    AudioBuffer<float> sidechainView;
    const AudioBuffer<float>* sidechain = nullptr;
    const MidiBuffer* midiIn = nullptr;
};

//==============================================================================
/** Statuszeile: was gerade auslöst, in einem Satz (für Anzeige und Auswahl). */
static String triggerStatus (KickDuckProcessor& p)
{
    const auto s = p.settings();
    const auto rate = rateNames[s.rate];
    switch (s.trigger)
    {
        case KickDuckDsp::triggerMidi:  return pb::tr ("status.midi");
        case KickDuckDsp::triggerAudio: return pb::tr (p.dsp.monitor.kickSource.load() == KickDuckDsp::sourceInput ? "status.audioIn" : "status.audioSc");
        default: break;
    }
    if (! p.transportPlaying.load() && p.dsp.monitor.kicks.load() == 0)
        return pb::tr ("status.syncStopped");
    return s.loop ? pb::tr ("status.syncLoop", rate) : pb::tr ("status.syncBar", rate);
}

//==============================================================================
// Oberfläche: FH Profi-Linie (kit/FhPro.h). Kein Mockup - Aufbau abgeleitet vom bisherigen Editor
// (große Anzeige oben randvoll, Kurven-Kacheln und Auto-Polarität darunter, Konsole unten). Design-Pixel, Inhalt 960 x 520.

namespace kdui
{
    namespace pro = pb::pro;

    /** Akzent FH Kick Duck (nicht in palette.json): OKLCH L 0,80 / 0,56 / 0,53, Ton 251° (zwischen Stabilizer und Clarity,
        nah am bisherigen Blau). Hell: 4,0 : 1 auf #ECEEF1 (Flächen), Text 4,6 : 1. */
    inline pro::Accent accent()
    {
        return { Colour (0xff8cc3fe), Colour (0xff0d76cd), Colour (0xff0a6dbe) };
    }

    /** Datenfarben der Wellen: Kick hell/dunkel neutral, 808 sandfarben. */
    inline Colour kickColour (const pro::Look& l)   { return l.dark ? Colour (236, 238, 241).withAlpha (0.85f) : Colour (0xff3a3f46); }
    inline Colour bassColour (const pro::Look& l)   { return l.dark ? Colour (0xffd8b46a) : Colour (0xff9a6b12); }
    inline Colour negColour (const pro::Look& l)    { return l.dark ? Colour (0xffff7a6e) : Colour (0xffc0392b); }

    inline String signedPercentFH (float v)
    {
        const int p = roundToInt (v);
        return (p > 0 ? "+" : p < 0 ? pro::fmt::realMinus ("-") : String()) + pro::fmt::percent ((float) std::abs (p));
    }

    /** Kleine Pfeil-/Symboltaste (Kapsel ctrl, Rand line2). */
    inline void drawKey (Graphics& g, Rectangle<float> r, bool hot, const pro::Look& look)
    {
        const auto& T = look.tokens();
        g.setColour (hot ? T.ctrlHi : T.ctrl);
        g.fillRoundedRectangle (r, 7.0f);
        g.setColour (T.line2);
        g.drawRoundedRectangle (r.reduced (0.5f), 7.0f, 1.0f);
    }

    inline void chevron (Graphics& g, Rectangle<float> r, bool right, Colour c, bool solid)
    {
        const float cx = r.getCentreX(), cy = r.getCentreY(), d = right ? 1.0f : -1.0f;
        Path p;
        if (solid)
        {
            p.addTriangle (cx + d * 5.0f, cy, cx - d * 4.0f, cy - 5.5f, cx - d * 4.0f, cy + 5.5f);
            g.setColour (c);
            g.fillPath (p);
            return;
        }
        p.startNewSubPath (cx - d * 2.0f, cy - 4.5f);
        p.lineTo (cx + d * 2.5f, cy);
        p.lineTo (cx - d * 2.0f, cy + 4.5f);
        g.setColour (c);
        g.strokePath (p, PathStrokeType (1.6f, PathStrokeType::curved, PathStrokeType::rounded));
    }

    //==============================================================================
    /** Große Anzeige oben (0..960 x 0..236) mit zwei Ansichten (Pillen oben rechts):
        KURVE    - das echte Signal eines Durchlaufs (Kick hell, 808 sandfarben), darüber die Duck-Kurve, Einsätze als Marken
                   und der Abspielkopf. Vorlage: waagrecht ziehen = Versatz, Doppelklick = kein Versatz.
                   Eigene Kurve: Klick setzt einen Punkt, Punkte ziehen, Doppelklick/Rechtsklick löscht, Ringe zwischen zwei
                   Punkten ziehen = Biegung (Doppelklick = gerade), Umschalt+Ziehen = Versatz.
        ERGEBNIS - der letzte Durchlauf, wie er herauskommt (Kick + 808), zoombar: Mausrad = Zoom, Ziehen = verschieben,
                   Doppelklick = Übergang bzw. alles. */
    class Display : public Component, public TooltipClient
    {
    public:
        explicit Display (KickDuckProcessor& p) : processor (p)
        {
            resultView = SystemStats::getEnvironmentVariable ("PB_DEMO_VIEW", {}) == "result";
            refreshCapture();
        }

        static constexpr float H = 236.0f;

        void paint (Graphics& g) override
        {
            const auto& look = pro::lookOf (*this);
            const auto& T = look.tokens();
            g.setColour (T.panel);
            g.fillRect (getLocalBounds().toFloat());
            g.setColour (T.line);
            g.fillRect (0.0f, H - 1.0f, (float) getWidth(), 1.0f);

            const auto pl = plot();
            for (int k = 0; k <= 8; ++k)
            {
                const float x = pl.getX() + pl.getWidth() * (float) k / 8.0f;
                g.setColour (k % 2 == 0 ? T.grid2 : T.grid);
                g.fillRect (x - 0.5f, pl.getY(), 1.0f, pl.getHeight());
            }
            g.setColour (T.grid);
            g.fillRect (pl.getX(), pl.getCentreY() - 0.5f, pl.getWidth(), 1.0f);

            if (resultView)
                paintResult (g, look);
            else
                paintCurve (g, look);
            paintHeader (g, look);
        }

        //--- Maus -------------------------------------------------------------------------
        void mouseMove (const MouseEvent& e) override
        {
            const int v = viewAt (e.position);
            const auto hit = resultView ? Hit {} : hitTestCurve (e.position);
            if (v != hoverView || hit.kind != hover.kind || hit.index != hover.index)
            {
                hoverView = v;
                hover = hit;
                repaint();
            }
            setMouseCursor (v >= 0 || hit.kind != Hit::none ? MouseCursor::PointingHandCursor
                            : ! plot().expanded (0.0f, 8.0f).contains (e.position) ? MouseCursor::NormalCursor
                            : resultView ? MouseCursor::DraggingHandCursor
                            : e.mods.isShiftDown() ? MouseCursor::LeftRightResizeCursor : MouseCursor::CrosshairCursor);
        }

        void mouseExit (const MouseEvent&) override { hoverView = -1; hover = {}; repaint(); }

        void mouseDown (const MouseEvent& e) override
        {
            drag = {};
            if (const int v = viewAt (e.position); v >= 0)
            {
                resultView = v == 1;
                repaint();
                return;
            }
            if (! plot().expanded (0.0f, 8.0f).contains (e.position))
                return;
            if (resultView)
            {
                drag.kind = Hit::pan;
                drag.startView0 = view0;
                return;
            }
            if (e.mods.isShiftDown())
            {
                drag.kind = Hit::shift;
                drag.startValue = processor.param ("shift");
                return;
            }

            // jede Form ist bearbeitbar: eine Vorlage wird beim ersten Ändern zur eigenen Variante (editableCurve)
            drag = hitTestCurve (e.position);
            if (e.mods.isPopupMenu() && drag.kind == Hit::point)
            {
                auto curve = editableCurve();
                deletePoint (curve, drag.index);
                drag = {};
                return;
            }
            if (drag.kind == Hit::bend)
                drag.startValue = effectiveCurve().p[(size_t) drag.index].bend;
            else if (drag.kind == Hit::none && effectiveCurve().n < kickduck::maxCurvePoints)
            {
                auto curve = editableCurve();
                const auto pt = toCurve (e.position);
                int at = 1;
                while (at < curve.n - 1 && curve.p[(size_t) at].x < pt.x)
                    ++at;
                for (int i = curve.n; i > at; --i)
                    curve.p[(size_t) i] = curve.p[(size_t) i - 1];
                curve.p[(size_t) at] = { pt.x, pt.y, 0.0f };
                ++curve.n;
                processor.writeCurve (curve);
                drag = { Hit::point, at };
            }
        }

        void mouseDrag (const MouseEvent& e) override
        {
            const auto pl = plot();
            if (drag.kind == Hit::pan)
            {
                const double span = view1 - view0;
                const double dx = (double) e.getDistanceFromDragStartX() / jmax (1.0f, pl.getWidth()) * span;
                setView (drag.startView0 - dx, drag.startView0 - dx + span);
                return;
            }
            if (drag.kind == Hit::shift)
            {
                const float delta = 100.0f * (float) e.getDistanceFromDragStartX() / jmax (1.0f, pl.getWidth());
                processor.setFromUi ("shift", jlimit (-50.0f, 50.0f, (float) roundToInt (drag.startValue + delta)));
                return;
            }
            if (drag.kind != Hit::point && drag.kind != Hit::bend)
                return;
            auto curve = editableCurve();
            if (drag.kind == Hit::point && drag.index < curve.n)
            {
                const auto pt = toCurve (e.position);
                auto& p = curve.p[(size_t) drag.index];
                if (drag.index > 0 && drag.index < curve.n - 1)
                    p.x = jlimit (curve.p[(size_t) drag.index - 1].x + 0.005f, curve.p[(size_t) drag.index + 1].x - 0.005f, pt.x);
                p.y = pt.y;
                processor.writeCurve (curve);
            }
            else if (drag.kind == Hit::bend && drag.index < curve.n - 1)
            {
                const float up = (float) -e.getDistanceFromDragStartY() / 70.0f;
                const bool rising = curve.p[(size_t) drag.index + 1].y >= curve.p[(size_t) drag.index].y;
                curve.p[(size_t) drag.index].bend = jlimit (-1.0f, 1.0f, drag.startValue + (rising ? -up : up));
                processor.writeCurve (curve);
            }
        }

        void mouseUp (const MouseEvent&) override { drag = {}; repaint(); }

        void mouseDoubleClick (const MouseEvent& e) override
        {
            if (viewAt (e.position) >= 0 || ! plot().expanded (0.0f, 8.0f).contains (e.position))
                return;
            if (resultView)
            {
                if (transition >= 0 && (view1 - view0) > 0.2 * captureRate)
                    zoomToTransition();
                else
                    setView (0.0, (double) jmax (1, (int) kick.size()));
                return;
            }
            if (e.mods.isShiftDown())
            {
                processor.setFromUi ("shift", 0.0f);
                return;
            }
            const auto hit = hitTestCurve (e.position);
            if (hit.kind == Hit::point)
            {
                auto curve = editableCurve();
                deletePoint (curve, hit.index);
            }
            else if (hit.kind == Hit::bend)
            {
                auto curve = editableCurve();
                curve.p[(size_t) hit.index].bend = 0.0f;
                processor.writeCurve (curve);
            }
        }

        void mouseWheelMove (const MouseEvent& e, const MouseWheelDetails& w) override
        {
            if (! resultView || kick.empty())
                return;
            const auto pl = plot();
            const double at = view0 + (view1 - view0) * jlimit (0.0, 1.0, (double) ((e.position.x - pl.getX()) / pl.getWidth()));
            const double factor = std::pow (0.82, (double) (w.deltaY * 4.0f));
            setView (at - (at - view0) * factor, at + (view1 - at) * factor);
        }

        String getTooltip() override
        {
            switch (viewAt (getMouseXYRelative().toFloat()))
            {
                case 0: return pb::tr ("tip.viewCurve");
                case 1: return pb::tr ("tip.viewResult");
                default: break;
            }
            return pb::tr (resultView ? "tip.result" : "tip.customEdit");
        }

        void refreshCapture()
        {
            KickDuckDsp::Capture cap;
            if (! processor.dsp.getCapture (cap) || cap.serial == captureSerial)
                return;
            captureSerial = cap.serial;
            captureRate = cap.sampleRate;
            const bool first = kick.empty();
            kick.assign (cap.kick, cap.kick + cap.length);
            bass.assign (cap.bass, cap.bass + cap.length);
            transition = cap.transition >= 0 ? cap.transition : estimateTransition();
            if (first)
            {
                if (transition >= 0)
                    zoomToTransition();
                else
                    setView (0.0, (double) cap.length);
            }
            else
                setView (view0, view1);
        }

        bool isCustom() const { return processor.settings().shapeIndex == kickduck::customShape; }

        /** Kurve, wie sie gerade wirkt: eigene Kurve oder die gewählte Vorlage als bearbeitbare Punkte. */
        kickduck::Curve effectiveCurve() const
        {
            return isCustom() ? processor.customCurve() : KickDuckProcessor::templateCurve (processor.settings().shapeIndex);
        }

        /** Vor dem ersten Ändern: Vorlage als eigene Variante übernehmen (Herkunft vermerkt), Form = Eigene. */
        kickduck::Curve editableCurve()
        {
            if (! isCustom())
            {
                const int base = processor.settings().shapeIndex;
                processor.writeCurveWithBase (KickDuckProcessor::templateCurve (base), base);
                processor.setFromUi ("shape", (float) kickduck::customShape);
            }
            return processor.customCurve();
        }
        bool isResultView() const { return resultView; }

    private:
        struct Hit
        {
            enum Kind { none, point, bend, shift, pan };
            Kind kind = none;
            int index = -1;
            float startValue = 0.0f;
            double startView0 = 0.0;
        };

        static Rectangle<float> plot()   { return { 14.0f, 40.0f, 932.0f, 180.0f }; }

        static Font pillFont()           { return pro::font (11.0f, pro::Weight::bold); }

        StringArray viewItems() const    { return { pro::upper (pb::tr ("label.viewCurve")), pro::upper (pb::tr ("label.viewResult")) }; }

        /** Pillen KURVE / ERGEBNIS, rechtsbündig vor der Legende. */
        Rectangle<float> viewPill (int i) const
        {
            const auto items = viewItems();
            const float w0 = pro::Pills::itemWidth (items[0], 9, 11.0f), w1 = pro::Pills::itemWidth (items[1], 9, 11.0f);
            const float x0 = legendX() - 24.0f - (w0 + 2.0f + w1);
            return i == 0 ? Rectangle<float> (x0, 8.0f, w0, 22.0f) : Rectangle<float> (x0 + w0 + 2.0f, 8.0f, w1, 22.0f);
        }

        float legendX() const
        {
            const auto f = pro::font (10.0f, pro::Weight::bold, 0.12f);
            return 946.0f - (12.0f + pro::textWidth (f, "KICK") + 14.0f + 12.0f + pro::textWidth (f, "808"));
        }

        int viewAt (Point<float> p) const { for (int i = 0; i < 2; ++i) if (viewPill (i).expanded (1.0f).contains (p)) return i; return -1; }

        //--- Kurve: Umrechnung Anzeige <-> Kurve ---------------------------------------
        float levelToY (float level) const
        {
            const auto pl = plot();
            const float shown = 1.0f - processor.settings().depth * (1.0f - level);
            return pl.getBottom() - pl.getHeight() * shown;
        }

        Point<float> curveToScreen (const kickduck::CurvePoint& p) const
        {
            const auto s = processor.settings();
            const auto pl = plot();
            float ph = p.x + s.shift;
            if (s.loop && s.trigger == KickDuckDsp::triggerSync)
                ph -= std::floor (ph);
            return { pl.getX() + pl.getWidth() * ph, levelToY (p.y) };
        }

        kickduck::CurvePoint toCurve (Point<float> pos) const
        {
            const auto pl = plot();
            const auto s = processor.settings();
            float x = (pos.x - pl.getX()) / pl.getWidth() - s.shift;
            if (s.loop && s.trigger == KickDuckDsp::triggerSync)
                x -= std::floor (x);
            const float shown = (pl.getBottom() - pos.y) / pl.getHeight();
            const float depth = jmax (0.05f, s.depth);
            return { jlimit (0.0f, 1.0f, x), jlimit (0.0f, 1.0f, 1.0f - (1.0f - shown) / depth), 0.0f };
        }

        Point<float> bendHandle (const kickduck::Curve& c, int i) const
        {
            const auto& a = c.p[(size_t) i];
            const auto& b = c.p[(size_t) i + 1];
            const float xm = 0.5f * (a.x + b.x);
            return curveToScreen ({ xm, kickduck::evalCurve (c, xm), 0.0f });
        }

        Hit hitTestCurve (Point<float> pos) const
        {
            const auto c = effectiveCurve();
            for (int i = 0; i < c.n; ++i)
                if (curveToScreen (c.p[(size_t) i]).getDistanceFrom (pos) < 8.0f)
                    return { Hit::point, i };
            for (int i = 0; i < c.n - 1; ++i)
                if (bendHandle (c, i).getDistanceFrom (pos) < 7.0f)
                    return { Hit::bend, i };
            return {};
        }

        void deletePoint (kickduck::Curve& c, int index)
        {
            if (index <= 0 || index >= c.n - 1)
                return;
            for (int i = index; i < c.n - 1; ++i)
                c.p[(size_t) i] = c.p[(size_t) i + 1];
            --c.n;
            processor.writeCurve (c);
        }

        /** Wellenform als glatte Linie mit weicher Füllung zur Mittellinie. */
        template <typename Fn>
        static void smoothWave (Graphics& g, int count, Fn pointAt, float baseline, Colour c, float fillAlpha)
        {
            if (count < 2)
                return;
            Path line;
            Point<float> prev = pointAt (0);
            line.startNewSubPath (prev);
            for (int i = 1; i < count; ++i)
            {
                const auto pt = pointAt (i);
                line.quadraticTo (prev, (prev + pt) * 0.5f);
                prev = pt;
            }
            line.lineTo (prev);
            Path fill (line);
            fill.lineTo (prev.x, baseline);
            fill.lineTo (pointAt (0).x, baseline);
            fill.closeSubPath();
            g.setColour (c.withMultipliedAlpha (fillAlpha));
            g.fillPath (fill);
            g.setColour (c);
            g.strokePath (line, PathStrokeType (1.4f, PathStrokeType::curved, PathStrokeType::rounded));
        }

        //--- Ansicht KURVE ----------------------------------------------------------------
        void paintCurve (Graphics& g, const pro::Look& look)
        {
            const auto& T = look.tokens();
            const auto acc = look.acc();
            const auto s = processor.settings();
            const auto pl = plot();
            auto& m = processor.dsp.monitor;
            constexpr int bins = KickDuckDsp::Monitor::bins;
            const auto bc = bassColour (look);

            float top = 1.0e-3f;
            for (int i = 0; i < bins; ++i)
                top = jmax (top, jmax (std::abs (m.inMin[(size_t) i].load()), m.inMax[(size_t) i].load(),
                                       std::abs (m.kickMin[(size_t) i].load()), m.kickMax[(size_t) i].load()));
            scale = jmax (top, scale * 0.97f);
            const float half = pl.getHeight() * 0.46f / scale, cy = pl.getCentreY(), w = pl.getWidth() / (float) bins;
            auto wave = [&] (const std::array<std::atomic<float>, bins>& lo, const std::array<std::atomic<float>, bins>& hi, Colour c, float fa)
            {
                smoothWave (g, bins, [&] (int i)
                {
                    const float v = 0.5f * (lo[(size_t) i].load() + hi[(size_t) i].load());
                    return Point<float> (pl.getX() + w * ((float) i + 0.5f), cy - v * half);
                }, cy, c, fa);
            };
            wave (m.outMin, m.outMax, bc, 0.22f);
            wave (m.kickMin, m.kickMax, kickColour (look), 0.12f);

            auto mark = [&] (float x, Colour c)
            {
                Path tri;
                tri.addTriangle (x - 4.0f, pl.getY(), x + 4.0f, pl.getY(), x, pl.getY() + 6.0f);
                g.setColour (c);
                g.fillPath (tri);
            };
            if (s.trigger != KickDuckDsp::triggerSync && m.kicks.load() > 0)
                mark (pl.getX() + 4.0f, acc);
            for (int i = 0; i < bins; ++i)
                if (const int e = m.marks[(size_t) i].load(); e != KickDuckDsp::eventNone)
                    mark (pl.getX() + w * ((float) i + 0.5f), e == KickDuckDsp::eventKick ? acc : bc);

            // Duck-Kurve (mit Mix-Tiefe, Loop nur bei Sync), Fläche darüber = Absenkung
            const bool looping = s.loop && s.trigger == KickDuckDsp::triggerSync;
            Path curve;
            constexpr int steps = 300;
            for (int i = 0; i <= steps; ++i)
            {
                const float ph = (float) i / steps;
                const float level = KickDuckDsp::curveLevel (s.shapeIndex, s.shift, ph, looping, &s.custom);
                const Point<float> p (pl.getX() + pl.getWidth() * ph, levelToY (level));
                if (i == 0) curve.startNewSubPath (p); else curve.lineTo (p);
            }
            Path fill (curve);
            fill.lineTo (pl.getRight(), pl.getY());
            fill.lineTo (pl.getX(), pl.getY());
            fill.closeSubPath();
            g.setGradientFill (ColourGradient::vertical (acc.withAlpha (look.dark ? 0.16f : 0.12f), pl.getY(), acc.withAlpha (0.02f), pl.getBottom()));
            g.fillPath (fill);
            pro::strokeGlow (g, curve, look.dark ? pro::mix (Colours::white, acc, 0.35f) : acc, 2.2f, 7.0f);

            {
                // Punkte und Biege-Ringe bei jeder Form (Vorlagen: blasser, bis man sie anfasst)
                const auto c = effectiveCurve();
                const bool tmpl = ! isCustom();
                for (int i = 0; i < c.n - 1; ++i)
                {
                    const auto h = bendHandle (c, i);
                    const bool hot = hover.kind == Hit::bend && hover.index == i;
                    if (tmpl && ! hot)
                        continue;
                    g.setColour (hot ? T.text : T.muted);
                    g.drawEllipse (Rectangle<float> (9.0f, 9.0f).withCentre (h), hot ? 1.6f : 1.2f);
                }
                for (int i = 0; i < c.n; ++i)
                {
                    const auto p = curveToScreen (c.p[(size_t) i]);
                    const bool hot = (hover.kind == Hit::point && hover.index == i) || (drag.kind == Hit::point && drag.index == i);
                    const float r = (hot ? pro::interact::hoverGrow : 1.0f) * (tmpl ? 4.0f : 5.0f);
                    g.setColour (Colours::white.withAlpha (tmpl && ! hot ? 0.6f : 1.0f));
                    g.fillEllipse (Rectangle<float> (2.0f * r, 2.0f * r).withCentre (p));
                    g.setColour (acc.withAlpha (tmpl && ! hot ? 0.6f : 1.0f));
                    g.drawEllipse (Rectangle<float> (2.0f * r, 2.0f * r).withCentre (p), 2.0f);
                }
            }

            // Abspielkopf
            const float x = pl.getX() + pl.getWidth() * jlimit (0.0f, 1.0f, m.phase.load());
            g.setColour (T.text.withAlpha (0.7f));
            g.fillRect (x - 0.6f, pl.getY(), 1.2f, pl.getHeight());
        }

        //--- Ansicht ERGEBNIS --------------------------------------------------------------
        int estimateTransition() const
        {
            const int n = (int) kick.size(), win = jmax (8, roundToInt (0.005 * captureRate));
            float ek = 0.0f, eb = 0.0f;
            const float rel = std::exp (-1.0f / (float) win);
            for (int i = 0; i < n; ++i)
            {
                ek = jmax (std::abs (kick[(size_t) i]), ek * rel);
                eb = jmax (std::abs (bass[(size_t) i]), eb * rel);
                if (i > roundToInt (0.01 * captureRate) && eb > 1.0e-3f && eb >= ek)
                    return i;
            }
            return -1;
        }

        void zoomToTransition()
        {
            const double half = 0.06 * captureRate;
            setView ((double) transition - half, (double) transition + half);
        }

        void setView (double a, double b)
        {
            const double len = (double) jmax (1, (int) kick.size());
            const double span = jlimit (0.002 * captureRate, len, b - a);
            a = jlimit (0.0, len - span, a);
            view0 = a;
            view1 = a + span;
            repaint();
        }

        void paintResult (Graphics& g, const pro::Look& look)
        {
            const auto& T = look.tokens();
            const auto acc = look.acc();
            const auto pl = plot();
            const auto lf = pro::font (10.0f, pro::Weight::semiBold, 0.0f, true);
            if (kick.empty())
            {
                pro::drawText (g, pb::tr ("status.resultEmpty"), pl, pro::font (12.0f, pro::Weight::semiBold), T.muted);
                return;
            }
            const int n = (int) kick.size();
            const double spp = (view1 - view0) / (double) jmax (1.0f, pl.getWidth());
            const auto sum = [&] (int i) { return kick[(size_t) i] + bass[(size_t) i]; };

            float top = 1.0e-3f;
            for (int i = jmax (0, (int) view0); i < jmin (n, (int) view1 + 1); ++i)
                top = jmax (top, std::abs (sum (i)), std::abs (kick[(size_t) i]), std::abs (bass[(size_t) i]));
            resultScale = jmax (top, resultScale * 0.9f);
            const float half = pl.getHeight() * 0.46f / resultScale, cy = pl.getCentreY();
            const auto xOf = [&] (double i) { return pl.getX() + (float) ((i - view0) / (view1 - view0)) * pl.getWidth(); };

            auto trace = [&] (auto value, Colour c, float width)
            {
                Path p;
                if (spp > 2.0)
                {
                    bool first = true;
                    for (int px = 0; px < (int) pl.getWidth(); ++px)
                    {
                        const int a = jlimit (0, n - 1, (int) (view0 + px * spp)), b = jlimit (a + 1, n, (int) (view0 + (px + 1) * spp));
                        float lo = value (a), hi = lo;
                        for (int i = a; i < b; ++i)
                        {
                            lo = jmin (lo, value (i));
                            hi = jmax (hi, value (i));
                        }
                        const Point<float> pt (pl.getX() + (float) px + 0.5f, cy - 0.5f * (lo + hi) * half);
                        if (first) { p.startNewSubPath (pt); first = false; } else p.lineTo (pt);
                    }
                }
                else
                {
                    bool started = false;
                    for (int i = jmax (0, (int) view0 - 1); i < jmin (n, (int) view1 + 2); ++i)
                    {
                        const Point<float> pt (xOf ((double) i), cy - value (i) * half);
                        if (! started) { p.startNewSubPath (pt); started = true; } else p.lineTo (pt);
                    }
                }
                g.setColour (c);
                g.strokePath (p, PathStrokeType (width, PathStrokeType::curved, PathStrokeType::rounded));
            };
            {
                Graphics::ScopedSaveState state (g);
                g.reduceClipRegion (pl.toNearestInt());
                trace ([&] (int i) { return kick[(size_t) i]; }, kickColour (look).withMultipliedAlpha (0.6f), 1.0f);
                trace ([&] (int i) { return bass[(size_t) i]; }, bassColour (look).withAlpha (0.8f), 1.0f);
                trace (sum, look.dark ? pro::mix (Colours::white, acc, 0.35f) : acc, 1.8f);
            }

            if (transition >= 0 && transition >= view0 && transition <= view1)
            {
                const float x = xOf ((double) transition);
                Path l, d;
                l.startNewSubPath (x, pl.getY());
                l.lineTo (x, pl.getBottom());
                const float dash[] = { 3.0f, 4.0f };
                PathStrokeType (1.0f).createDashedStroke (d, l, dash, 2);
                g.setColour (acc);
                g.fillPath (d);
                pro::drawText (g, pro::upper (pb::tr ("label.handover")), { x + 5.0f, pl.getY() + 2.0f, 120.0f, pro::lineHeight (9.5f) },
                               pro::font (9.5f, pro::Weight::bold, 0.12f), look.accText(), Justification::centredLeft);
            }

            const double ms0 = 1000.0 * view0 / captureRate, ms1 = 1000.0 * view1 / captureRate;
            double step = 1.0;
            for (double st : { 1.0, 2.0, 5.0, 10.0, 20.0, 50.0, 100.0 })
                if ((ms1 - ms0) / st <= 8.0) { step = st; break; }
            for (double ms = std::ceil (ms0 / step) * step; ms <= ms1; ms += step)
                pro::drawText (g, pro::fmt::number (ms, 0) + " ms", { xOf (ms * captureRate / 1000.0) - 30.0f, pl.getBottom() + 2.0f, 60.0f, 13.0f },
                               lf, T.faint);
        }

        //--- Kopf der Anzeige -------------------------------------------------------------
        void paintHeader (Graphics& g, const pro::Look& look)
        {
            const auto& T = look.tokens();
            const auto acc = look.acc();
            auto& m = processor.dsp.monitor;
            const int kicks = m.kicks.load(), notes = m.bassNotes.load();
            if (kicks != lastKicks)  { lastKicks = kicks;  flash = 1.0f; }
            if (notes != lastNotes)  { lastNotes = notes;  bassFlash = 1.0f; }

            const auto dot = [&] (Point<float> c, bool on, Colour col)
            {
                const auto r = Rectangle<float> (7.0f, 7.0f).withCentre (c);
                if (on)
                {
                    Path p;
                    p.addEllipse (r);
                    DropShadow (col, 6, {}).drawForPath (g, p);
                    g.setColour (col);
                    g.fillPath (p);
                }
                else
                {
                    g.setColour (T.faint);
                    g.drawEllipse (r.reduced (0.75f), 1.5f);
                }
            };
            dot ({ 20.0f, 19.0f }, flash > 0.2f || processor.settings().trigger == KickDuckDsp::triggerSync, acc);
            flash *= 0.82f;

            const auto text = resultView ? pb::tr ("status.result") : triggerStatus (processor);
            pro::drawText (g, text, { 32.0f, 8.0f, viewPill (0).getX() - 44.0f, 22.0f }, pro::font (12.5f, pro::Weight::semiBold), T.text,
                           Justification::centredLeft);

            pro::Pills::draw (g, viewPill (0).getUnion (viewPill (1)), viewItems(), resultView ? 1 : 0, 22, 9, 11.0f, 2.0f, look);

            const auto f = pro::font (10.0f, pro::Weight::bold, 0.12f);
            float x = legendX();
            dot ({ x + 3.5f, 19.0f }, flash > 0.2f, kickColour (look));
            x += 12.0f;
            pro::drawText (g, "KICK", { x, 8.0f, 40.0f, 22.0f }, f, T.muted, Justification::centredLeft);
            x += pro::textWidth (f, "KICK") + 14.0f;
            dot ({ x + 3.5f, 19.0f }, bassFlash > 0.2f || m.bassActive.load(), bassColour (look));
            x += 12.0f;
            pro::drawText (g, "808", { x, 8.0f, 40.0f, 22.0f }, f, T.muted, Justification::centredLeft);
            bassFlash *= 0.82f;
        }

        KickDuckProcessor& processor;
        bool resultView = false;
        int hoverView = -1;
        Hit hover, drag;
        float scale = 0.1f, resultScale = 0.1f, flash = 0.0f, bassFlash = 0.0f;
        int lastKicks = 0, lastNotes = 0;
        std::vector<float> kick, bass;
        int captureSerial = -1, transition = -1;
        double captureRate = 48000.0, view0 = 0.0, view1 = 1.0;
    };

    //==============================================================================
    /** Kurvenwahl: 16 Vorlagen und die eigene Kurve als Kacheln (2 x 9), dazu "Als eigene"; darüber äußere Pfeile =
        Kurve wechseln, innere = Versatz (1 %, mit Umschalt 5 %).
        Bearbeitete Vorlage (in der Anzeige geändert): ihre Kachel zeigt die geänderte Kurve, einen Akzent-Punkt und
        oben rechts "Zurücksetzen". Die Vorlage selbst bleibt; ein Klick auf die Kachel holt die Bearbeitung zurück. */
    class ShapePanel : public Component, public TooltipClient
    {
    public:
        explicit ShapePanel (KickDuckProcessor& p) : processor (p) {}

        void paint (Graphics& g) override
        {
            const auto& look = pro::lookOf (*this);
            const auto& T = look.tokens();
            const auto acc = look.acc();
            const auto s = processor.settings();
            const int base = processor.customBase();
            const int sel = selectedTile();
            pro::drawPanel (g, getLocalBounds().toFloat(), look, 10.0f);

            for (int b = 0; b < 4; ++b)
            {
                const auto cell = arrowCell (b);
                drawKey (g, cell, b == hoverArrow, look);
                chevron (g, cell, b >= 2, b == hoverArrow ? T.text : T.muted, b == 0 || b == 3);
            }

            // Name der Kurve (bearbeitet: Zusatz), Versatz rechts
            const auto mid = Rectangle<float> (arrowCell (1).getRight() + 10.0f, arrowCell (1).getY(), arrowCell (2).getX() - arrowCell (1).getRight() - 20.0f, rowH);
            const auto nf = pro::font (13.0f, pro::Weight::bold);
            pro::drawText (g, String (sel + 1), mid.withWidth (20.0f), pro::font (13.0f, pro::Weight::bold, 0.0f, true), look.accText(),
                           Justification::centredLeft);
            const auto name = pb::tr (shapeKeys[sel]);
            const float nw = pro::textWidth (nf, name);
            pro::drawText (g, name, mid.withTrimmedLeft (20.0f).withWidth (nw + 1.0f), nf, T.text, Justification::centredLeft);
            if (isEdited (sel, s, base))
                pro::drawText (g, String::charToString ((juce_wchar) 0x00b7) + " " + pb::tr ("label.edited"),
                               mid.withTrimmedLeft (20.0f + nw + 6.0f).withWidth (160.0f), pro::font (12.0f, pro::Weight::semiBold), look.accText(),
                               Justification::centredLeft);
            const auto cap = pro::upper (pb::tr ("param.shift"));
            const auto cf = pro::font (10.0f, pro::Weight::bold, 0.13f);
            const auto vf = pro::font (12.0f, pro::Weight::semiBold, 0.0f, true);
            const auto val = signedPercentFH (s.shift * 100.0f);
            const float vw = pro::textWidth (vf, val);
            pro::drawText (g, val, mid.withTrimmedLeft (mid.getWidth() - vw - 1.0f), vf, T.text, Justification::centredRight);
            pro::drawText (g, cap, mid.withTrimmedRight (vw + 8.0f).withTrimmedLeft (mid.getWidth() * 0.6f), cf, T.muted, Justification::centredRight);

            for (int i = 0; i < numChoices; ++i)
            {
                const auto cell = tileCell (i);
                const bool selected = i == sel, hot = i == hoverTile;
                const bool edited = i == base;                                      // Vorlage mit Bearbeitung
                const bool ownEmpty = i == kickduck::customShape && base >= 0;      // eigene Kurve gehört gerade einer Vorlage
                g.setColour (selected ? look.A (look.dark ? 0.15f : 0.10f) : (hot ? T.ctrlHi : T.ctrl));
                g.fillRoundedRectangle (cell, 7.0f);
                g.setColour (selected ? acc : T.line2);
                g.drawRoundedRectangle (cell.reduced (0.5f), 7.0f, selected ? 1.5f : 1.0f);

                if (ownEmpty)
                {
                    pro::drawText (g, pro::upper (pb::tr ("choice.shape.custom")), cell.reduced (3.0f, 0.0f), pro::font (9.0f, pro::Weight::bold, 0.08f),
                                   hot ? T.text : T.faint);
                    continue;
                }

                const auto r = cell.reduced (9.0f, 8.0f);
                Path p;
                for (int k = 0; k <= 40; ++k)
                {
                    const float x = (float) k / 40.0f;
                    const float y = i == kickduck::customShape || edited ? kickduck::evalCurve (s.custom, x) : kickduck::shape (i, x);
                    const Point<float> pt (r.getX() + r.getWidth() * x, r.getBottom() - r.getHeight() * y);
                    if (k == 0) p.startNewSubPath (pt); else p.lineTo (pt);
                }
                if (selected)
                    pro::strokeGlow (g, p, acc, 2.0f, 6.0f);
                else
                {
                    g.setColour (hot ? T.text : T.muted);
                    g.strokePath (p, PathStrokeType (1.5f, PathStrokeType::curved, PathStrokeType::rounded));
                }

                if (edited)
                {
                    // Punkt "bearbeitet" oben links, Zurücksetzen oben rechts
                    g.setColour (acc);
                    g.fillEllipse (Rectangle<float> (6.0f, 6.0f).withCentre ({ cell.getX() + 8.0f, cell.getY() + 8.0f }));
                    const auto rb = resetBox (i);
                    const bool rhot = hoverReset;
                    g.setColour (rhot ? T.ctrlHi : (look.dark ? Colour (20, 22, 26).withAlpha (0.85f) : Colours::white.withAlpha (0.9f)));
                    g.fillEllipse (rb);
                    g.setColour (rhot ? acc : T.line2);
                    g.drawEllipse (rb.reduced (0.5f), 1.0f);
                    drawResetIcon (g, rb.reduced (3.5f), rhot ? T.text : T.muted);
                }
            }

            {
                const auto cell = tileCell (numChoices);
                const bool hot = hoverTile == numChoices;
                g.setColour (hot ? T.ctrlHi : Colours::transparentBlack);
                g.fillRoundedRectangle (cell, 7.0f);
                Path border, dashed;
                border.addRoundedRectangle (cell.reduced (0.5f), 7.0f);
                const float dash[] = { 3.0f, 3.0f };
                PathStrokeType (1.0f).createDashedStroke (dashed, border, dash, 2);
                g.setColour (T.line2);
                g.fillPath (dashed);
                const auto c = hot ? T.text : T.muted;
                const auto ic = Point<float> (cell.getCentreX(), cell.getY() + 13.0f);
                g.setColour (c);
                g.fillRect (ic.x - 6.0f, ic.y - 0.75f, 12.0f, 1.5f);
                g.fillRect (ic.x - 0.75f, ic.y - 6.0f, 1.5f, 12.0f);
                pro::drawText (g, pro::upper (pb::tr ("label.makeCustom")), cell.withTrimmedTop (22.0f).reduced (3.0f, 0.0f).withHeight (14.0f),
                               pro::font (9.0f, pro::Weight::bold, 0.08f), c);
            }
        }

        void mouseMove (const MouseEvent& e) override
        {
            const int a = arrowAt (e.position), tl = tileAt (e.position);
            const bool r = onReset (e.position);
            if (a != hoverArrow || tl != hoverTile || r != hoverReset)
            {
                hoverArrow = a;
                hoverTile = tl;
                hoverReset = r;
                setMouseCursor (a >= 0 || tl >= 0 ? MouseCursor::PointingHandCursor : MouseCursor::NormalCursor);
                repaint();
            }
        }

        void mouseExit (const MouseEvent&) override { hoverArrow = hoverTile = -1; hoverReset = false; repaint(); }

        void mouseDown (const MouseEvent& e) override
        {
            const auto s = processor.settings();
            const int base = processor.customBase();
            if (onReset (e.position))
            {
                // Bearbeitung verwerfen: zurück auf die Vorlage, eigene Kurve wieder leer
                processor.writeCurveWithBase (KickDuckProcessor::defaultCustomCurve(), -1);
                processor.setFromUi ("shape", (float) base);
            }
            else if (const int tl = tileAt (e.position); tl == numChoices)
            {
                // Als eigene: aktuelle Kurve (Vorlage oder Bearbeitung) wird zur rein eigenen Kurve
                processor.writeCurveWithBase (s.shapeIndex == kickduck::customShape ? processor.customCurve()
                                                                                      : KickDuckProcessor::templateCurve (s.shapeIndex), -1);
                processor.setFromUi ("shape", (float) kickduck::customShape);
            }
            else if (tl >= 0)
                selectTile (tl, base);
            else if (const int a = arrowAt (e.position); a >= 0)
            {
                if (a == 0 || a == 3)
                    selectTile ((selectedTile() + (a == 0 ? numChoices - 1 : 1)) % numChoices, base);
                else
                {
                    const float step = e.mods.isShiftDown() ? 5.0f : 1.0f;
                    processor.setFromUi ("shift", jlimit (-50.0f, 50.0f, processor.param ("shift") + (a == 1 ? -step : step)));
                }
            }
            repaint();
        }

        String getTooltip() override
        {
            const auto pos = getMouseXYRelative().toFloat();
            if (onReset (pos))
                return pb::tr ("tip.resetEdit");
            switch (arrowAt (pos))
            {
                case 0: return pb::tr ("tip.prevShape");
                case 1: return pb::tr ("tip.shiftLeft");
                case 2: return pb::tr ("tip.shiftRight");
                case 3: return pb::tr ("tip.nextShape");
                default: break;
            }
            if (const int tl = tileAt (pos); tl == numChoices)
                return pb::tr ("tip.makeCustom");
            else if (tl == kickduck::customShape)
                return pb::tr ("tip.customTile");
            else if (tl >= 0)
                return tl == processor.customBase() ? pb::tr ("tip.tileEdited", tl + 1, pb::tr (shapeKeys[tl]))
                                                    : pb::tr ("tip.tile", tl + 1, pb::tr (shapeKeys[tl]));
            return {};
        }

    private:
        static constexpr float pad = 8.0f, rowH = 26.0f, gap = 6.0f, arrowW = 34.0f;

        /** Gewählte Kachel: bei eigener Kurve mit Herkunft die Kachel der Vorlage. */
        int selectedTile() const
        {
            const int shape = processor.settings().shapeIndex, base = processor.customBase();
            return shape == kickduck::customShape && base >= 0 ? base : shape;
        }

        static bool isEdited (int tile, const KickDuckDsp::Settings& s, int base)
        {
            return s.shapeIndex == kickduck::customShape && base >= 0 && tile == base;
        }

        /** Kachel wählen: die bearbeitete Vorlage holt ihre Bearbeitung zurück; "Eigene" übernimmt den Speicher. */
        void selectTile (int tl, int base)
        {
            if (tl == kickduck::customShape && base >= 0)
                processor.writeCurveWithBase (processor.customCurve(), -1);
            processor.setFromUi ("shape", (float) (tl == base ? kickduck::customShape : tl));
        }

        static void drawResetIcon (Graphics& g, Rectangle<float> r, Colour c)
        {
            // Kreispfeil gegen den Uhrzeigersinn
            const auto ctr = r.getCentre();
            const float rad = r.getWidth() * 0.5f;
            Path a;
            a.addCentredArc (ctr.x, ctr.y, rad, rad, 0.0f, degreesToRadians (-60.0f), degreesToRadians (230.0f), true);
            g.setColour (c);
            g.strokePath (a, PathStrokeType (1.3f, PathStrokeType::curved, PathStrokeType::rounded));
            const auto tip = ctr + Point<float> (rad * std::sin (degreesToRadians (-60.0f)), -rad * std::cos (degreesToRadians (-60.0f)));
            Path head;
            head.addTriangle (tip.x - 2.6f, tip.y - 2.2f, tip.x + 2.4f, tip.y - 0.6f, tip.x - 0.4f, tip.y + 2.6f);
            g.fillPath (head);
        }

        Rectangle<float> inner() const { return getLocalBounds().toFloat().reduced (pad); }

        Rectangle<float> arrowCell (int b) const
        {
            const auto r = inner();
            const float x = b == 0 ? r.getX() : b == 1 ? r.getX() + arrowW + 4.0f : b == 2 ? r.getRight() - 2.0f * arrowW - 4.0f : r.getRight() - arrowW;
            return { x, r.getY(), arrowW, rowH };
        }

        Rectangle<float> tileCell (int i) const
        {
            const auto r = inner().withTrimmedTop (rowH + gap);
            const float w = (r.getWidth() - 8.0f * gap) / 9.0f, h = (r.getHeight() - gap) / 2.0f;
            return { r.getX() + (float) (i % 9) * (w + gap), r.getY() + (float) (i / 9) * (h + gap), w, h };
        }

        Rectangle<float> resetBox (int tile) const
        {
            const auto c = tileCell (tile);
            return { c.getRight() - 18.0f, c.getY() + 3.0f, 15.0f, 15.0f };
        }

        bool onReset (Point<float> p) const
        {
            const int base = processor.customBase();
            return base >= 0 && resetBox (base).expanded (2.0f).contains (p);
        }

        int arrowAt (Point<float> p) const { for (int b = 0; b < 4; ++b) if (arrowCell (b).contains (p)) return b; return -1; }
        int tileAt (Point<float> p) const { for (int i = 0; i <= numChoices; ++i) if (tileCell (i).contains (p)) return i; return -1; }

        KickDuckProcessor& processor;
        int hoverArrow = -1, hoverTile = -1;
        bool hoverReset = false;
    };

    //==============================================================================
    /** Auto-Polarität: Schild AUTO-POLARITÄT, Zustand, Modus (808 ausrichten / Verschmelzen als Pillen), was korrigiert
        wurde und eine Mini-Anzeige vorher/nachher (Ausrichten: Summe ohne/mit Korrektur). */
    class PolarityPanel : public Component, public SettableTooltipClient
    {
    public:
        explicit PolarityPanel (KickDuckProcessor& p)
            : processor (p), tag (p.params, "autopol", "param.autopol"), mode (p.params, "polMode", 22, 9, 11.0f)
        {
            addAndMakeVisible (tag);
            addAndMakeVisible (mode);
            pb::setTooltipKey (*this, "tip.polarity");
            tag.setTooltipKey ("tip.polarity");
        }

        void resized() override
        {
            tag.setBounds (12, 10, tag.preferredSize().x, 24);
            mode.setBounds (12, 42, mode.preferredSize().x, 22);
        }

        void paint (Graphics& g) override
        {
            const auto& look = pro::lookOf (*this);
            const auto& T = look.tokens();
            const auto acc = look.acc();
            auto& m = processor.dsp.monitor;
            const auto s = processor.settings();
            const bool on = s.autoPolarity, merge = s.polarityMode == KickDuckDsp::modeMerge;
            const int state = m.polarityState.load();
            const float w = (float) getWidth();
            pro::drawPanel (g, getLocalBounds().toFloat(), look, 10.0f);

            static const char* statusKeys[] = { "pol.off", "pol.noSidechain", "pol.listening", "pol.noBass", "pol.inPhase", "pol.corrected" };
            String status = pb::tr (statusKeys[jlimit (0, 5, state)]);
            if (on && merge && s.trigger != KickDuckDsp::triggerAudio)
                status = pb::tr ("pol.needsAudio");
            else if (on && merge && state == KickDuckDsp::polCorrected)
                status = pb::tr ("pol.merged");
            pro::drawText (g, pro::upper (status), { (float) tag.getRight() + 8.0f, 10.0f, w - (float) tag.getRight() - 20.0f, 24.0f },
                           pro::font (9.5f, pro::Weight::bold, 0.12f), on && state == KickDuckDsp::polCorrected ? look.accText() : T.muted,
                           Justification::centredRight);

            const bool measured = on && (state == KickDuckDsp::polCorrected || state == KickDuckDsp::polInPhase);
            String what;
            if (merge)
            {
                what = pb::tr ("pol.mergeInfo", pro::fmt::number (m.mergeKickHz.load(), 0), pro::fmt::number (m.mergeBassHz.load(), 0));
                const float ms = m.mergePhaseMs.load();
                what << "  " << String::charToString ((juce_wchar) 0x00b7) << "  "
                     << (ms > 0.0f ? "+" : ms < 0.0f ? pro::fmt::realMinus ("-") : String()) << pro::fmt::number (std::abs (ms), 1) << " ms";
            }
            else
            {
                const float ms = m.shiftMs.load();
                what = pb::tr (m.polarity.load() < 0 ? "pol.flipped" : "pol.normal");
                what << "  " << String::charToString ((juce_wchar) 0x00b7) << "  "
                     << (ms > 0.0f ? "+" : ms < 0.0f ? pro::fmt::realMinus ("-") : String()) << pro::fmt::number (std::abs (ms), 2) << " ms";
            }

            const auto scope = Rectangle<float> (12.0f, 72.0f, w - 24.0f, (float) getHeight() - 82.0f);
            const auto lf = pro::font (9.5f, pro::Weight::bold, 0.1f);
            g.setColour (look.dark ? Colour (12, 14, 16).withAlpha (0.6f) : Colours::white.withAlpha (0.75f));
            g.fillRoundedRectangle (scope, 7.0f);
            g.setColour (T.line2);
            g.drawRoundedRectangle (scope.reduced (0.5f), 7.0f, 1.0f);
            g.setColour (T.grid);
            g.fillRect (scope.getX() + 1.0f, scope.getCentreY() - 0.5f, scope.getWidth() - 2.0f, 1.0f);

            // was gerade korrigiert wird: oben links im Bild (Legende oben rechts)
            pro::drawText (g, what, { scope.getX() + 8.0f, scope.getY() + 3.0f, scope.getWidth() * 0.62f, 12.0f },
                           pro::font (10.5f, pro::Weight::semiBold, 0.0f, true), measured ? T.text : T.faint, Justification::centredLeft);

            const bool valid = on && (merge ? m.mergeValid.load() : m.scopeValid.load());
            if (! valid)
            {
                pro::drawText (g, pb::tr ("pol.scopeEmpty"), scope.reduced (8.0f, 0.0f), pro::font (11.0f, pro::Weight::semiBold), T.faint);
                return;
            }
            constexpr int pts = KickDuckDsp::Monitor::scopePoints;
            const auto pl = scope.reduced (6.0f, 6.0f).withTrimmedTop (12.0f);
            auto line = [&] (auto value, float half)
            {
                Path p;
                for (int i = 0; i < pts; ++i)
                {
                    const Point<float> pt (pl.getX() + pl.getWidth() * (float) i / (float) (pts - 1), pl.getCentreY() - value (i) * half);
                    if (i == 0) p.startNewSubPath (pt); else p.lineTo (pt);
                }
                return p;
            };
            const auto bright = look.dark ? pro::mix (Colours::white, acc, 0.35f) : acc;
            String beforeKey = "label.before", afterKey = "label.after";
            if (merge)
            {
                float top = 1.0e-4f;
                for (int i = 0; i < pts; ++i)
                    top = jmax (top, std::abs (m.mergeBefore[(size_t) i].load()), std::abs (m.mergeAfter[(size_t) i].load()));
                const float half = pl.getHeight() * 0.5f / top;
                g.setColour (acc.withAlpha (0.45f));
                g.fillRect (pl.getCentreX() - 0.5f, pl.getY(), 1.0f, pl.getHeight());
                g.setColour (negColour (look).withAlpha (0.75f));
                g.strokePath (line ([&] (int i) { return m.mergeBefore[(size_t) i].load(); }, half), PathStrokeType (1.0f));
                g.setColour (bright);
                g.strokePath (line ([&] (int i) { return m.mergeAfter[(size_t) i].load(); }, half),
                              PathStrokeType (1.8f, PathStrokeType::curved, PathStrokeType::rounded));
            }
            else
            {
                float top = 1.0e-4f;
                for (int i = 0; i < pts; ++i)
                {
                    const float k = m.scopeKick[(size_t) i].load();
                    top = jmax (top, std::abs (k + m.scopeBass[(size_t) i].load()), std::abs (k + m.scopeBassRaw[(size_t) i].load()));
                }
                const float half = pl.getHeight() * 0.5f / top;
                g.setColour (negColour (look).withAlpha (0.75f));
                g.strokePath (line ([&] (int i) { return m.scopeKick[(size_t) i].load() + m.scopeBassRaw[(size_t) i].load(); }, half),
                              PathStrokeType (1.0f));
                g.setColour (bright);
                g.strokePath (line ([&] (int i) { return m.scopeKick[(size_t) i].load() + m.scopeBass[(size_t) i].load(); }, half),
                              PathStrokeType (1.8f, PathStrokeType::curved, PathStrokeType::rounded));
            }

            // Legende rechts oben im Bild
            float x = scope.getRight() - 8.0f;
            for (auto [key, c] : { std::pair<String, Colour> { afterKey, bright }, { beforeKey, negColour (look) } })
            {
                const auto t = pro::upper (pb::tr (key));
                const float tw = pro::textWidth (lf, t);
                x -= tw;
                pro::drawText (g, t, { x, scope.getY() + 3.0f, tw + 1.0f, 12.0f }, lf, T.muted, Justification::centredLeft);
                x -= 14.0f;
                g.setColour (c);
                g.fillRoundedRectangle ({ x, scope.getY() + 8.0f, 10.0f, 2.5f }, 1.0f);
                x -= 10.0f;
            }
        }

    private:
        KickDuckProcessor& processor;
        pro::GlowTag tag;
        pro::Pills mode;
    };

    //==============================================================================
    /** Beschriftung über einer Gruppe (Großbuchstaben, muted). */
    class Caption : public Component
    {
    public:
        explicit Caption (String k) : key (std::move (k))   { setInterceptsMouseClicks (false, false); }

        void paint (Graphics& g) override
        {
            pro::drawText (g, pro::upper (pb::tr (key)), getLocalBounds().toFloat(), pro::font (10.5f, pro::Weight::bold, 0.13f),
                           pro::lookOf (*this).tokens().muted, Justification::centredLeft);
        }

    private:
        String key;
    };

    //==============================================================================
    /** Band-Anzeige (unten rechts): Kopfzeile mit Frequenz-Feld (BAND und LISTEN legt der Editor darüber), darunter
        das Spektrum 20 Hz bis 1 kHz logarithmisch: Spur (vor dem Ducken) und, bei Audio-Auslöser mit Sidechain, der
        Sidechain. Die Band-Frequenz ist eine waagerecht ziehbare Linie, der geduckte Bereich darunter ist getönt.
        Bei Band aus bleibt alles sichtbar, aber abgeblendet. */
    class BandPanel : public Component, public SettableTooltipClient
    {
    public:
        static constexpr int numPoints = 160;
        static constexpr float fLo = 20.0f, fHi = 1000.0f, dbLo = -84.0f, dbHi = -6.0f;

        explicit BandPanel (KickDuckProcessor& p) : processor (p), hz (p.params, "bandHz")
        {
            track.fill (0.0f);
            side.fill (0.0f);
            setTooltip (pb::tr ("tip.bandHz"));
        }

        /** Breite der Kopfzeile links, die BAND/LISTEN frei lassen müssen. */
        static constexpr float headerH = 24.0f, pad = 12.0f;

        /** Spektren rechnen und glätten (je Bild, dt = Sekunden seit dem letzten): Anstieg ~25 ms, Abfall ~300 ms. */
        void update (double dt)
        {
            const float up = pb::smooth::approach (dt, 25.0f), down = pb::smooth::approach (dt, 300.0f);
            analyse (processor.trackTap, track, up, down);
            showSidechain = processor.settings().trigger == KickDuckDsp::triggerAudio && processor.dsp.monitor.sidechainActive.load();
            if (showSidechain)
                analyse (processor.sidechainTap, side, up, down);
            first = false;
            repaint();
        }

        Rectangle<float> scope() const
        {
            return { pad, pad + headerH + 8.0f, (float) getWidth() - 2.0f * pad, (float) getHeight() - pad - headerH - 18.0f };
        }

        void paint (Graphics& g) override
        {
            const auto& look = pro::lookOf (*this);
            const auto& T = look.tokens();
            const bool on = bandOn();
            pro::drawPanel (g, getLocalBounds().toFloat(), look, 10.0f);

            // Kopfzeile: Frequenz-Feld
            {
                Graphics::ScopedSaveState s (g);
                g.setOpacity (on ? 1.0f : 0.4f);
                pro::drawText (g, pro::upper (pb::tr ("label.freq")), { pad, pad, 44.0f, headerH },
                               pro::font (10.5f, pro::Weight::bold, 0.13f), T.muted, Justification::centredLeft);
                chipArea = pro::drawChip (g, { pad + 46.0f, pad + 1.0f }, pro::fmt::hz (hz.plain()), look,
                                          dragging || hoverChip ? pro::ChipStyle::accent : pro::ChipStyle::plain);
            }

            const auto sc = scope();
            g.setColour (look.dark ? Colour (12, 14, 16).withAlpha (0.6f) : Colours::white.withAlpha (0.75f));
            g.fillRoundedRectangle (sc, 7.0f);
            g.setColour (T.line2);
            g.drawRoundedRectangle (sc.reduced (0.5f), 7.0f, 1.0f);

            Graphics::ScopedSaveState s (g);
            g.reduceClipRegion (sc.reduced (1.0f).toNearestInt());
            if (! on)
                g.beginTransparencyLayer (0.4f);

            // Raster und Achse
            const auto lf = pro::font (9.0f, pro::Weight::semiBold, 0.0f, true);
            for (float f : { 50.0f, 100.0f, 200.0f, 500.0f })
            {
                const float x = xOf (f);
                g.setColour (T.grid);
                g.fillRect (x - 0.5f, sc.getY() + 1.0f, 1.0f, sc.getHeight() - 2.0f);
                pro::drawText (g, String ((int) f), { x + 3.0f, sc.getBottom() - 13.0f, 30.0f, 11.0f },
                               lf, T.faint, Justification::centredLeft);
            }

            // geduckter Bereich (unter der Band-Frequenz)
            const float bx = xOf (hz.plain());
            g.setColour (look.A (look.dark ? 0.10f : 0.08f));
            g.fillRect (Rectangle<float>::leftTopRightBottom (sc.getX(), sc.getY(), bx, sc.getBottom()));

            // Spektren: Spur als Fläche, Sidechain als Linie
            auto curve = [&] (const std::array<float, numPoints>& v, bool closed)
            {
                Path p;
                const auto area = sc.reduced (1.0f, 4.0f).withTrimmedTop (12.0f);   // Platz für die Legende
                std::vector<Point<float>> pts;
                for (int i = 0; i < numPoints; ++i)
                    pts.push_back ({ area.getX() + area.getWidth() * (float) i / (float) (numPoints - 1),
                                     area.getBottom() - area.getHeight() * v[(size_t) i] });
                pb::smooth::addCurve (p, pts);
                if (closed)
                {
                    p.lineTo (area.getRight(), sc.getBottom());
                    p.lineTo (area.getX(), sc.getBottom());
                    p.closeSubPath();
                }
                return p;
            };
            const auto tc = bassColour (look), kc = kickColour (look);
            if (showSidechain)
            {
                g.setColour (kc.withMultipliedAlpha (0.10f));
                g.fillPath (curve (side, true));
            }
            g.setColour (tc.withAlpha (look.dark ? 0.20f : 0.16f));
            g.fillPath (curve (track, true));
            g.setColour (tc.withAlpha (0.9f));
            g.strokePath (curve (track, false), PathStrokeType (1.4f, PathStrokeType::curved, PathStrokeType::rounded));
            if (showSidechain)
            {
                g.setColour (kc);
                g.strokePath (curve (side, false), PathStrokeType (1.2f, PathStrokeType::curved, PathStrokeType::rounded));
            }

            // Legende oben rechts
            {
                float x = sc.getRight() - 8.0f;
                const auto f = pro::font (9.5f, pro::Weight::bold, 0.1f);
                auto item = [&] (const String& key, Colour c)
                {
                    const auto text = pro::upper (pb::tr (key));
                    const float w = pro::textWidth (f, text);
                    x -= w;
                    pro::drawText (g, text, { x, sc.getY() + 4.0f, w, 12.0f }, f, T.muted, Justification::centredLeft);
                    x -= 14.0f;
                    g.setColour (c);
                    g.fillRoundedRectangle (x, sc.getY() + 9.0f, 10.0f, 2.0f, 1.0f);
                    x -= 10.0f;
                };
                if (showSidechain)
                    item ("label.sidechain", kc);
                item ("label.track", tc);
            }

            // Band-Linie mit Griff
            const auto lc = look.lineColour();
            Path line;
            line.startNewSubPath (bx, sc.getY() + 2.0f);
            line.lineTo (bx, sc.getBottom() - 2.0f);
            pro::strokeGlow (g, line, lc, dragging || hoverLine ? 2.0f : 1.5f, 6.0f);
            const float r = dragging || hoverLine ? 5.0f * pro::interact::hoverGrow : 5.0f;
            const Point<float> knob (bx, sc.getY() + 12.0f);
            g.setColour (look.acc());
            g.fillEllipse (Rectangle<float> (2.0f * r, 2.0f * r).withCentre (knob));
            g.setColour (look.dark ? Colour (12, 14, 16) : Colours::white);
            g.drawEllipse (Rectangle<float> (2.0f * r, 2.0f * r).withCentre (knob), 1.5f);

            if (! on)
                g.endTransparencyLayer();
        }

        //--- Bedienung: Linie (oder Feld) waagerecht ziehen, Mausrad fein, Doppelklick = Standard ---------------------
        void mouseMove (const MouseEvent& e) override
        {
            const bool l = nearLine (e.position), c = chipArea.contains (e.position);
            if (l != hoverLine || c != hoverChip)
            {
                hoverLine = l;
                hoverChip = c;
                setMouseCursor (l || c ? MouseCursor::LeftRightResizeCursor : MouseCursor::NormalCursor);
                repaint();
            }
        }

        void mouseExit (const MouseEvent&) override
        {
            hoverLine = hoverChip = false;
            repaint();
        }

        void mouseDown (const MouseEvent& e) override
        {
            if (! bandOn() || ! (nearLine (e.position) || chipArea.contains (e.position)))
                return;
            dragging = true;
            onChip = chipArea.contains (e.position);
            startValue = hz.value01();
            startX = e.position.x;
            hz.begin();
            repaint();
        }

        void mouseDrag (const MouseEvent& e) override
        {
            if (! dragging)
                return;
            const bool fine = e.mods.isShiftDown();
            if (onChip)
            {
                hz.set01 (jlimit (0.0f, 1.0f, startValue + pro::interact::dragDelta (e.position.x - startX, 200.0f, fine)));
                return;
            }
            const float f = freqOf (fine ? xOf (freqOfValue (startValue)) + (e.position.x - startX) * pro::interact::fineFactor
                                         : e.position.x);
            hz.setPlain (jlimit (30.0f, 500.0f, f));
        }

        void mouseUp (const MouseEvent&) override
        {
            if (dragging)
                hz.end();
            dragging = false;
            repaint();
        }

        void mouseDoubleClick (const MouseEvent& e) override
        {
            if (bandOn() && (nearLine (e.position) || chipArea.contains (e.position)))
                hz.reset();
        }

        void mouseWheelMove (const MouseEvent& e, const MouseWheelDetails& w) override
        {
            if (! bandOn() || ! (scope().contains (e.position) || chipArea.contains (e.position)))
                return;
            hz.setOnce01 (jlimit (0.0f, 1.0f, hz.value01() + pro::interact::wheelDelta (w, true)));
        }

    private:
        bool bandOn() const { return processor.param ("band") > 0.5f; }

        float xOf (float f) const
        {
            const auto sc = scope();
            return sc.getX() + sc.getWidth() * std::log (jlimit (fLo, fHi, f) / fLo) / std::log (fHi / fLo);
        }

        float freqOf (float x) const
        {
            const auto sc = scope();
            return fLo * std::pow (fHi / fLo, jlimit (0.0f, 1.0f, (x - sc.getX()) / sc.getWidth()));
        }

        float freqOfValue (float v01) const
        {
            return hz.get() != nullptr ? hz.get()->convertFrom0to1 (v01) : 120.0f;
        }

        bool nearLine (Point<float> p) const
        {
            const auto sc = scope();
            return p.y >= sc.getY() && p.y <= sc.getBottom() && std::abs (p.x - xOf (hz.plain())) <= 8.0f;
        }

        /** FFT des Abgriffs, je Anzeigepunkt der Pegel (0..1), geglättet. */
        void analyse (const SpectrumTap& tap, std::array<float, numPoints>& shown, float up, float down)
        {
            tap.latest (fftData.data());
            for (int i = 0; i < SpectrumTap::fftSize; ++i)
                fftData[(size_t) i] *= window[(size_t) i];
            std::fill (fftData.begin() + SpectrumTap::fftSize, fftData.end(), 0.0f);
            fft.performFrequencyOnlyForwardTransform (fftData.data());

            const float binHz = (float) (jmax (8000.0, tap.sampleRate.load()) / SpectrumTap::fftSize);
            constexpr int lastBin = SpectrumTap::fftSize / 2 - 1;
            levels.resize ((size_t) numPoints);
            for (int i = 0; i < numPoints; ++i)
            {
                // Punkt i deckt [f0, f1); schmaler als ein Bin: weiche Kurve durch die Bins, sonst Höchstwert
                const float f0 = fLo * std::pow (fHi / fLo, ((float) i - 0.5f) / (float) (numPoints - 1));
                const float f1 = fLo * std::pow (fHi / fLo, ((float) i + 0.5f) / (float) (numPoints - 1));
                const float m = pb::smooth::peakAt (fftData.data(), lastBin + 1, 0.5f * (f0 + f1) / binHz, f0 / binHz, f1 / binHz);
                const float db = Decibels::gainToDecibels (m * 4.0f / (float) SpectrumTap::fftSize, -120.0f);
                levels[(size_t) i] = jlimit (0.0f, 1.0f, (db - dbLo) / (dbHi - dbLo));
            }
            pb::smooth::gaussian (levels, 1.5f, scratch);
            for (int i = 0; i < numPoints; ++i)
            {
                const float lv = levels[(size_t) i];
                auto& v = shown[(size_t) i];
                v = first ? lv : v + (lv - v) * (lv > v ? up : down);
            }
        }

        KickDuckProcessor& processor;
        pro::ParamRef hz;
        std::array<float, numPoints> track, side;
        std::vector<float> levels, scratch;
        bool showSidechain = false, first = true;
        bool dragging = false, onChip = false, hoverLine = false, hoverChip = false;
        float startValue = 0.0f, startX = 0.0f;
        mutable Rectangle<float> chipArea;
        dsp::FFT fft { SpectrumTap::fftOrder };
        std::array<float, SpectrumTap::fftSize> window = []
        {
            std::array<float, SpectrumTap::fftSize> w;
            for (int i = 0; i < SpectrumTap::fftSize; ++i)
                w[(size_t) i] = 0.5f - 0.5f * std::cos (MathConstants<float>::twoPi * (float) i / (float) (SpectrumTap::fftSize - 1));
            return w;
        }();
        std::array<float, 2 * SpectrumTap::fftSize> fftData {};
    };

    //==============================================================================
    class Editor : public pro::Editor
    {
    public:
        explicit Editor (KickDuckProcessor& p)
            : pro::Editor (p, kdui::accent()), processor (p),
              display (p), shapes (p), polarity (p),
              mix (p.params, "mix"),
              triggerCap ("param.trigger"), trigger (p.params, "trigger", 24, 12, 12.0f),
              loop (p.params, "loop", "param.loop"),
              rate (p.params, "rate", 56), shift (p.params, "shift", 56),
              bandPanel (p), band (p.params, "band", "param.band"), listen (p.params, "listen", "label.listen")
        {
            auto& c = content();
            for (juce::Component* comp : std::initializer_list<juce::Component*> {
                     &display, &shapes, &polarity, &mix, &triggerCap, &trigger, &loop, &rate, &shift, &bandPanel, &band, &listen })
                c.addAndMakeVisible (comp);

            mix.setDiameter (92.0f);
            mix.setTooltipKey ("tip.mix");
            trigger.setTooltipKey ("tip.trigger");
            loop.setTooltipKey ("tip.loop");
            band.setTooltipKey ("tip.band");
            listen.setTooltipKey ("tip.listen");
            shift.setFormatter ([] (float v) { return signedPercentFH (v); });
            shift.setBipolar (true);

            layoutContent();
            tick();
            bandPanel.update (0.0);
            clock = std::make_unique<pb::smooth::FrameClock> (bandPanel, [this] (double dt) { bandPanel.update (dt); });
        }

    protected:
        void layoutContent() override
        {
            // Anzeige oben randvoll (0..236), darunter Kurven-Kacheln (16..600) und Auto-Polarität (612..944), Konsole unten
            display.setBounds (0, 0, designW, (int) Display::H);
            shapes.setBounds (16, 246, 584, 136);
            polarity.setBounds (612, 246, 332, 136);

            constexpr int top = 390;
            mix.setTopCentre (78, top);
            triggerCap.setBounds (170, top + 8, 200, 14);
            trigger.setBounds (170, top + 28, trigger.preferredSize().x, 24);
            loop.setBounds (170, top + 64, loop.preferredSize().x, 24);
            rate.setTopCentre (432, top + 10);
            shift.setTopCentre (532, top + 10);
            // Band-Anzeige unter der Auto-Polarität, BAND und LISTEN rechts in ihrer Kopfzeile
            bandPanel.setBounds (612, top, 332, 520 - 8 - top);
            const int bw = band.preferredSize().x, lw = listen.preferredSize().x, gap = 8;
            const int right = bandPanel.getRight() - (int) BandPanel::pad, y = top + (int) BandPanel::pad;
            listen.setBounds (right - lw, y, lw, 24);
            band.setBounds (right - lw - gap - bw, y, bw, 24);
        }

        void tick() override
        {
            const bool bandOn = processor.param ("band") > 0.5f;
            const bool sync = roundToInt (processor.param ("trigger")) == KickDuckDsp::triggerSync;
            setEnabled (listen, bandOn);
            setEnabled (loop, sync);

            display.refreshCapture();
            display.repaint();
            shapes.repaint();
            polarity.repaint();
            mix.setActivityDb (-Decibels::gainToDecibels (jmax (1.0e-4f, processor.dsp.monitor.gain.load()), -100.0f));

            const String hint = display.isResultView() ? String() : "hint.customEdit";
            if (hint != shownHint)
            {
                shownHint = hint;
                setHintKey (hint);
            }
        }

    private:
        static void setEnabled (Component& c, bool on)
        {
            c.setAlpha (on ? 1.0f : 0.4f);
            c.setInterceptsMouseClicks (on, on);
        }

        KickDuckProcessor& processor;
        Display display;
        ShapePanel shapes;
        PolarityPanel polarity;
        pro::RingKnob mix;
        Caption triggerCap;
        pro::Pills trigger;
        pro::GlowTag loop;
        pro::Knob rate, shift;
        BandPanel bandPanel;
        pro::GlowTag band, listen;
        String shownHint { "-" };
        std::unique_ptr<pb::smooth::FrameClock> clock;   // zuletzt: wird zuerst gelöscht
    };
}

AudioProcessorEditor* KickDuckProcessor::createEditor()
{
    if (SystemStats::getEnvironmentVariable ("PB_DEMO", {}).isNotEmpty())
        runDemo();
    return new kdui::Editor (*this);
}

AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new KickDuckProcessor(); }
