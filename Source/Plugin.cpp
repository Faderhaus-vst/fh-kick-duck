#include "PbPlugin.h"
#include "KickDuckDsp.h"
#include "PbLayout.h"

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

    ds::AluLookAndFeel* aluOf (Component& c) { return dynamic_cast<ds::AluLookAndFeel*> (&c.getLookAndFeel()); }
    const ds::AluTheme& themeOf (Component& c) { if (auto* l = aluOf (c)) return l->theme(); return ds::AluTheme::get (ds::isDark()); }
    Colour colourOf (Component& c) { if (auto* l = aluOf (c)) return l->getPluginColour(); return ds::AluTheme::aluIndigo(); }

    /** Zahl mit Dezimalkomma im Deutschen. */
    String number (float v, int decimals)
    {
        auto s = decimals <= 0 ? String (roundToInt (v)) : String (v, decimals);
        return pb::i18n::current() == pb::Language::german ? s.replaceCharacter ('.', ',') : s;
    }

    /** Vorzeichen-Prozent mit echtem Minus: "+5 %", "−12 %". */
    String signedPercent (float fraction)
    {
        const int p = roundToInt (fraction * 100.0f);
        return ds::alu::withRealMinus ((p > 0 ? "+" : "") + String (p) + " %");
    }

    /** Wellenform als glatte Linie (1,5 px, runde Ecken) mit weicher Füllung (30 %) zur Mittellinie (Schema 7e.1). */
    template <typename Fn>
    void smoothWave (Graphics& g, int count, Fn pointAt, float baseline, Colour c)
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
        g.setColour (c.withAlpha (0.30f));
        g.fillPath (fill);
        g.setColour (c);
        g.strokePath (line, PathStrokeType (1.5f, PathStrokeType::curved, PathStrokeType::rounded));
    }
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

    // Auslöser und Loop sitzen groß in der Anzeige (Auswahl mit Erklärung), nicht im Kopf
    // Die Reglerzeile (Takt, Versatz, Auto-Polarität) baut die Anzeige selbst: Auto-Polarität ist eine flache LED-Taste
    // auf Knopfhöhe (7e; Kit-Lücke, siehe pb::spot in PbLayout.h)
    StringArray getEditorParameters() const override { return {}; }
    Point<int> getEditorSize() const override { return { 1040, 680 }; }
    Colour getPluginColour() const override { return ds::alu::pluginColour ("Kick Duck"); }
    std::unique_ptr<Component> createDisplay() override;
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
        setDspLatency (KickDuckDsp::latencyFor (param ("autopol") > 0.5f, newSampleRate, roundToInt (param ("polMode"))));
    }

    void resetDsp() override { dsp.reset(); }

    void processDsp (AudioBuffer<float>& buffer) override
    {
        const auto t = transport();
        transportPlaying = t.playing;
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
        if (SystemStats::getEnvironmentVariable ("PB_DEMO_CUSTOM", {}).isNotEmpty())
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
            dsp.process (main, &sc, nullptr, settings(), {});
        }
    }

    KickDuckDsp dsp;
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
/** Große Anzeige mit zwei Ansichten (Tasten oben rechts):
    KURVE    - das echte Signal eines Durchlaufs als Wellenform (gelb blass = Eingang vor dem Ducking, hell = Ausgang,
               blau = Kick am Sidechain), darüber die Duck-Kurve, erkannte Einsätze als Marken und der Abspielkopf.
               Vorlage: waagrecht ziehen verschiebt die Kurve, Doppelklick = kein Versatz.
               Eigene Kurve: Klick setzt einen Punkt, Punkte ziehen, Doppelklick löscht, die kleinen Ringe zwischen zwei
               Punkten ziehen = Biegung des Abschnitts (Doppelklick = gerade), Umschalt+Ziehen = Versatz.
    ERGEBNIS - der letzte Durchlauf so, wie er herauskommt (Kick + 808, verbunden), zoombar: Mausrad = Zoom,
               Ziehen = verschieben, Doppelklick = auf den Übergang bzw. alles. */
class WaveView : public pb::Display, public TooltipClient
{
public:
    explicit WaveView (KickDuckProcessor& p) : processor (p)
    {
        resultView = SystemStats::getEnvironmentVariable ("PB_DEMO_VIEW", {}) == "result";
        refreshCapture();
    }

    //--- Zeichnen ---------------------------------------------------------------------
    void paintBackground (Graphics& g, Rectangle<float> area, const ds::AluTheme& t, Colour) override
    {
        const auto plot = plotArea (area);
        for (int k = 0; k <= 8; ++k)
        {
            const float x = plot.getX() + plot.getWidth() * (float) k / 8.0f;
            g.setColour (k % 2 == 0 ? t.gridStrong : t.grid);
            g.drawVerticalLine (roundToInt (x), plot.getY(), plot.getBottom());
        }
        g.setColour (t.grid);
        g.drawHorizontalLine (roundToInt (plot.getCentreY()), plot.getX(), plot.getRight());
    }

    void paintContent (Graphics& g, Rectangle<float> area, const ds::AluTheme& t, Colour pc) override
    {
        if (resultView)
            paintResult (g, area, t, pc);
        else
            paintCurve (g, area, t, pc);
        paintHeader (g, area, t, pc);
    }

    //--- Maus -------------------------------------------------------------------------
    void mouseMove (const MouseEvent& e) override
    {
        const int v = viewButtonAt (e.position);
        const auto hit = resultView || ! isCustom() ? Hit {} : hitTest (e.position);
        if (v != hoverView || hit.kind != hover.kind || hit.index != hover.index)
        {
            hoverView = v;
            hover = hit;
            repaint();
        }
        setMouseCursor (v >= 0 || hit.kind != Hit::none ? MouseCursor::PointingHandCursor
                        : resultView ? MouseCursor::DraggingHandCursor
                        : isCustom() ? MouseCursor::CrosshairCursor : MouseCursor::LeftRightResizeCursor);
    }

    void mouseExit (const MouseEvent&) override { hoverView = -1; hover = {}; repaint(); }

    void mouseDown (const MouseEvent& e) override
    {
        drag = {};
        if (const int v = viewButtonAt (e.position); v >= 0)
        {
            resultView = v == 1;
            repaint();
            return;
        }
        if (resultView)
        {
            drag.kind = Hit::pan;
            drag.startView0 = view0;
            return;
        }
        if (! isCustom() || e.mods.isShiftDown())
        {
            drag.kind = Hit::shift;
            drag.startValue = processor.param ("shift");
            return;
        }

        auto curve = processor.customCurve();
        drag = hitTest (e.position);
        if (e.mods.isPopupMenu() && drag.kind == Hit::point)
        {
            deletePoint (curve, drag.index);
            drag = {};
            return;
        }
        if (drag.kind == Hit::bend)
            drag.startValue = curve.p[(size_t) drag.index].bend;
        else if (drag.kind == Hit::none && curve.n < kickduck::maxCurvePoints)
        {
            // neuen Punkt einfügen und gleich ziehen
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
        if (drag.kind == Hit::pan)
        {
            const double span = view1 - view0;
            const double dx = (double) e.getDistanceFromDragStartX() / jmax (1.0f, plotArea (wellArea()).getWidth()) * span;
            setView (drag.startView0 - dx, drag.startView0 - dx + span);
            return;
        }
        if (drag.kind == Hit::shift)
        {
            const float delta = 100.0f * (float) e.getDistanceFromDragStartX() / jmax (1.0f, plotArea (wellArea()).getWidth());
            processor.setFromUi ("shift", jlimit (-50.0f, 50.0f, (float) roundToInt (drag.startValue + delta)));
            return;
        }
        auto curve = processor.customCurve();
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
            // nach oben ziehen hebt die Mitte des Abschnitts an
            const float up = (float) -e.getDistanceFromDragStartY() / 70.0f;
            const bool rising = curve.p[(size_t) drag.index + 1].y >= curve.p[(size_t) drag.index].y;
            curve.p[(size_t) drag.index].bend = jlimit (-1.0f, 1.0f, drag.startValue + (rising ? -up : up));
            processor.writeCurve (curve);
        }
    }

    void mouseUp (const MouseEvent&) override { drag = {}; }

    void mouseDoubleClick (const MouseEvent& e) override
    {
        if (viewButtonAt (e.position) >= 0)
            return;
        if (resultView)
        {
            // zwischen Übergang und ganzem Durchlauf wechseln
            if (transition >= 0 && (view1 - view0) > 0.2 * captureRate)
                zoomToTransition();
            else
                setView (0.0, (double) jmax (1, (int) kick.size()));
            return;
        }
        if (! isCustom())
        {
            processor.setFromUi ("shift", 0.0f);
            return;
        }
        auto curve = processor.customCurve();
        const auto hit = hitTest (e.position);
        if (hit.kind == Hit::point)
            deletePoint (curve, hit.index);
        else if (hit.kind == Hit::bend)
        {
            curve.p[(size_t) hit.index].bend = 0.0f;
            processor.writeCurve (curve);
        }
    }

    void mouseWheelMove (const MouseEvent& e, const MouseWheelDetails& w) override
    {
        if (! resultView || kick.empty())
            return;
        const auto plot = plotArea (wellArea());
        const double at = view0 + (view1 - view0) * jlimit (0.0, 1.0, (double) ((e.position.x - plot.getX()) / plot.getWidth()));
        const double factor = std::pow (0.82, (double) (w.deltaY * 4.0f));
        setView (at - (at - view0) * factor, at + (view1 - at) * factor);
    }

    String getTooltip() override
    {
        switch (viewButtonAt (getMouseXYRelative().toFloat()))
        {
            case 0: return pb::tr ("tip.viewCurve");
            case 1: return pb::tr ("tip.viewResult");
            default: break;
        }
        return pb::tr (resultView ? "tip.result" : (isCustom() ? "tip.customEdit" : "tip.wave"));
    }

    /** Neue Aufnahme übernehmen (Timer des Editors). */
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

private:
    struct Hit
    {
        enum Kind { none, point, bend, shift, pan };
        Kind kind = none;
        int index = -1;
        float startValue = 0.0f;
        double startView0 = 0.0;
    };

    static Rectangle<float> plotArea (Rectangle<float> area) { return area.reduced (12.0f, 0.0f).withTrimmedTop (28.0f).withTrimmedBottom (14.0f); }

    bool isCustom() const { return processor.settings().shapeIndex == kickduck::customShape; }

    Rectangle<float> viewButton (int i) const
    {
        const auto r = wellArea();
        const float w = 74.0f, right = r.getRight() - 160.0f;
        return { right - (float) (2 - i) * (w + 4.0f), r.getY() + 6.0f, w, 17.0f };
    }

    int viewButtonAt (Point<float> p) const { for (int i = 0; i < 2; ++i) if (viewButton (i).contains (p)) return i; return -1; }

    //--- Kurve: Umrechnung Anzeige <-> Kurve -------------------------------------------
    float depthForDisplay() const { return processor.settings().depth; }

    /** Pegel (0..1) -> y in der Anzeige (mit Mix-Tiefe wie im Klang). */
    float levelToY (float level, Rectangle<float> plot) const
    {
        const float shown = 1.0f - depthForDisplay() * (1.0f - level);
        return plot.getBottom() - plot.getHeight() * shown;
    }

    /** Punkt der eigenen Kurve -> Anzeige (x mit Versatz). */
    Point<float> curveToScreen (const kickduck::CurvePoint& p, Rectangle<float> plot) const
    {
        const auto s = processor.settings();
        float ph = p.x + s.shift;
        if (s.loop && s.trigger == KickDuckDsp::triggerSync)
            ph -= std::floor (ph);
        return { plot.getX() + plot.getWidth() * ph, levelToY (p.y, plot) };
    }

    kickduck::CurvePoint toCurve (Point<float> pos) const
    {
        const auto plot = plotArea (wellArea());
        const auto s = processor.settings();
        float x = (pos.x - plot.getX()) / plot.getWidth() - s.shift;
        if (s.loop && s.trigger == KickDuckDsp::triggerSync)
            x -= std::floor (x);
        const float shown = (plot.getBottom() - pos.y) / plot.getHeight();
        const float depth = jmax (0.05f, depthForDisplay());
        return { jlimit (0.0f, 1.0f, x), jlimit (0.0f, 1.0f, 1.0f - (1.0f - shown) / depth), 0.0f };
    }

    Point<float> bendHandle (const kickduck::Curve& c, int i, Rectangle<float> plot) const
    {
        const auto& a = c.p[(size_t) i];
        const auto& b = c.p[(size_t) i + 1];
        const float xm = 0.5f * (a.x + b.x);
        return curveToScreen ({ xm, kickduck::evalCurve (c, xm), 0.0f }, plot);
    }

    Hit hitTest (Point<float> pos) const
    {
        const auto plot = plotArea (wellArea());
        const auto c = processor.customCurve();
        for (int i = 0; i < c.n; ++i)
            if (curveToScreen (c.p[(size_t) i], plot).getDistanceFrom (pos) < 8.0f)
                return { Hit::point, i };
        for (int i = 0; i < c.n - 1; ++i)
            if (bendHandle (c, i, plot).getDistanceFrom (pos) < 7.0f)
                return { Hit::bend, i };
        return {};
    }

    void deletePoint (kickduck::Curve& c, int index)
    {
        if (index <= 0 || index >= c.n - 1)
            return;   // erster und letzter Punkt bleiben
        for (int i = index; i < c.n - 1; ++i)
            c.p[(size_t) i] = c.p[(size_t) i + 1];
        --c.n;
        processor.writeCurve (c);
    }

    //--- Ansicht KURVE ----------------------------------------------------------------
    void paintCurve (Graphics& g, Rectangle<float> area, const ds::AluTheme& t, Colour pc)
    {
        const auto s = processor.settings();
        const auto plot = plotArea (area);
        auto& m = processor.dsp.monitor;
        constexpr int bins = KickDuckDsp::Monitor::bins;
        const Colour bc = t.data808;

        // echtes Signal: kleinster/größter Wert je Spalte, automatisch skaliert
        float top = 1.0e-3f;
        for (int i = 0; i < bins; ++i)
            top = jmax (top, jmax (std::abs (m.inMin[(size_t) i].load()), m.inMax[(size_t) i].load(),
                                   std::abs (m.kickMin[(size_t) i].load()), m.kickMax[(size_t) i].load()));
        scale = jmax (top, scale * 0.97f);
        const float half = plot.getHeight() * 0.46f / scale, cy = plot.getCentreY(), w = plot.getWidth() / (float) bins;
        // Wellenform als glatte Linie mit weicher Füllung (7e.1): Kick hell, 808 (Ausgang nach dem Ducking) sandfarben.
        // Je Spalte die Mitte aus kleinstem und größtem Wert - bei tiefen Wellen der Signalverlauf, ohne Balken.
        auto wave = [&] (const std::array<std::atomic<float>, bins>& lo, const std::array<std::atomic<float>, bins>& hi, Colour c)
        {
            smoothWave (g, bins, [&] (int i)
            {
                const float v = 0.5f * (lo[(size_t) i].load() + hi[(size_t) i].load());
                return Point<float> (plot.getX() + w * ((float) i + 0.5f), cy - v * half);
            }, cy, c);
        };
        wave (m.outMin, m.outMax, bc);         // 808 / Ausgang
        wave (m.kickMin, m.kickMax, t.dataKick);  // Kick am Sidechain

        // erkannte Einsätze als Marken oben (MIDI/Audio: der Auslöser selbst ist der Anfang des Durchlaufs)
        auto mark = [&] (float x, Colour c)
        {
            Path tri;
            tri.addTriangle (x - 4.0f, plot.getY(), x + 4.0f, plot.getY(), x, plot.getY() + 6.0f);
            g.setColour (c);
            g.fillPath (tri);
        };
        if (s.trigger != KickDuckDsp::triggerSync && m.kicks.load() > 0)
            mark (plot.getX() + 4.0f, pc);
        for (int i = 0; i < bins; ++i)
            if (const int e = m.marks[(size_t) i].load(); e != KickDuckDsp::eventNone)
                mark (plot.getX() + w * ((float) i + 0.5f), e == KickDuckDsp::eventKick ? pc : bc);

        // Duck-Kurve (mit Mix-Tiefe, Loop nur bei Sync)
        const bool looping = s.loop && s.trigger == KickDuckDsp::triggerSync;
        Path curve;
        constexpr int steps = 300;
        for (int i = 0; i <= steps; ++i)
        {
            const float ph = (float) i / steps;
            const float level = KickDuckDsp::curveLevel (s.shapeIndex, s.shift, ph, looping, &s.custom);
            const Point<float> p (plot.getX() + plot.getWidth() * ph, levelToY (level, plot));
            if (i == 0) curve.startNewSubPath (p); else curve.lineTo (p);
        }
        Path fill (curve);
        fill.lineTo (plot.getRight(), plot.getY());
        fill.lineTo (plot.getX(), plot.getY());
        fill.closeSubPath();
        g.setColour (pc.withAlpha (0.08f));
        g.fillPath (fill);   // Fläche über der Kurve = Absenkung
        ds::alu::strokeGlow (g, curve, pc, 2.0f, 2.2f);

        // eigene Kurve: Punkte und Biege-Ringe
        if (s.shapeIndex == kickduck::customShape)
        {
            const auto& c = s.custom;
            for (int i = 0; i < c.n - 1; ++i)
            {
                const auto h = bendHandle (c, i, plot);
                const bool hot = hover.kind == Hit::bend && hover.index == i;
                g.setColour (hot ? t.readout : t.scale);
                g.drawEllipse (Rectangle<float> (9.0f, 9.0f).withCentre (h), hot ? 1.6f : 1.2f);
            }
            for (int i = 0; i < c.n; ++i)
            {
                const auto p = curveToScreen (c.p[(size_t) i], plot);
                const bool hot = (hover.kind == Hit::point && hover.index == i) || (drag.kind == Hit::point && drag.index == i);
                const float r = hot ? 6.5f : 5.0f;
                g.setColour (pc);
                g.fillEllipse (Rectangle<float> (2.0f * r, 2.0f * r).withCentre (p));
                g.setColour (t.readout);
                g.drawEllipse (Rectangle<float> (2.0f * r, 2.0f * r).withCentre (p), 1.3f);
            }
            g.setFont (ds::alu::scaleFont());
            g.setColour (t.scale);
            g.drawText (pb::tr ("hint.customEdit"), plotArea (area).withTop (plot.getBottom() + 1.0f).withHeight (13.0f),
                        Justification::centredLeft);
        }

        // Abspielkopf
        const float ph = jlimit (0.0f, 1.0f, m.phase.load());
        const float x = plot.getX() + plot.getWidth() * ph;
        g.setColour (t.readout.withAlpha (0.75f));
        g.drawLine (x, plot.getY(), x, plot.getBottom(), 1.2f);
    }

    //--- Ansicht ERGEBNIS --------------------------------------------------------------
    int estimateTransition() const
    {
        // ohne Verschmelzen: dort, wo die 808 lauter wird als die ausklingende Kick (Hüllkurven, 5 ms)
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

    void paintResult (Graphics& g, Rectangle<float> area, const ds::AluTheme& t, Colour pc)
    {
        const auto plot = plotArea (area);
        if (kick.empty())
        {
            g.setFont (ds::alu::scaleFont());
            g.setColour (t.scale);
            g.drawText (pb::tr ("status.resultEmpty"), plot, Justification::centred);
            return;
        }
        const Colour bc = t.data808;
        const int n = (int) kick.size();
        const double spp = (view1 - view0) / (double) jmax (1.0f, plot.getWidth());   // Samples je Pixel
        const auto sum = [&] (int i) { return kick[(size_t) i] + bass[(size_t) i]; };

        float top = 1.0e-3f;
        for (int i = jmax (0, (int) view0); i < jmin (n, (int) view1 + 1); ++i)
            top = jmax (top, std::abs (sum (i)), std::abs (kick[(size_t) i]), std::abs (bass[(size_t) i]));
        resultScale = jmax (top, resultScale * 0.9f);
        const float half = plot.getHeight() * 0.46f / resultScale, cy = plot.getCentreY();
        const auto xOf = [&] (double i) { return plot.getX() + (float) ((i - view0) / (view1 - view0)) * plot.getWidth(); };

        auto trace = [&] (auto value, Colour c, float width)
        {
            Path p;
            if (spp > 2.0)
            {
                // weit gezoomt: je Pixel die Mitte aus kleinstem und größtem Wert als glatte Linie (keine Balken, 7e.1)
                bool first = true;
                for (int px = 0; px < (int) plot.getWidth(); ++px)
                {
                    const int a = jlimit (0, n - 1, (int) (view0 + px * spp)), b = jlimit (a + 1, n, (int) (view0 + (px + 1) * spp));
                    float lo = value (a), hi = lo;
                    for (int i = a; i < b; ++i)
                    {
                        lo = jmin (lo, value (i));
                        hi = jmax (hi, value (i));
                    }
                    const Point<float> pt (plot.getX() + (float) px + 0.5f, cy - 0.5f * (lo + hi) * half);
                    if (first) { p.startNewSubPath (pt); first = false; } else p.lineTo (pt);
                }
                g.setColour (c);
                g.strokePath (p, PathStrokeType (width, PathStrokeType::curved, PathStrokeType::rounded));
                return;
            }
            bool started = false;
            for (int i = jmax (0, (int) view0 - 1); i < jmin (n, (int) view1 + 2); ++i)
            {
                const Point<float> pt (xOf ((double) i), cy - value (i) * half);
                if (! started) { p.startNewSubPath (pt); started = true; } else p.lineTo (pt);
            }
            g.setColour (c);
            g.strokePath (p, PathStrokeType (width, PathStrokeType::curved, PathStrokeType::rounded));
        };
        trace ([&] (int i) { return kick[(size_t) i]; }, t.dataKick.withAlpha (0.55f), 1.0f);
        trace ([&] (int i) { return bass[(size_t) i]; }, bc.withAlpha (0.75f), 1.0f);
        trace (sum, pc, 1.8f);

        // Übergabepunkt
        if (transition >= 0 && transition >= view0 && transition <= view1)
        {
            const float x = xOf ((double) transition);
            g.setColour (pc.withAlpha (0.6f));
            for (float y = plot.getY(); y < plot.getBottom(); y += 6.0f)
                g.drawVerticalLine (roundToInt (x), y, jmin (plot.getBottom(), y + 3.0f));
            g.setFont (ds::alu::scaleFont());
            g.setColour (pc);
            g.drawText (pb::tr ("label.handover"), Rectangle<float> (x + 4.0f, plot.getY() + 2.0f, 120.0f, 12.0f), Justification::centredLeft);
        }

        // Zeitachse in ms
        g.setFont (ds::alu::scaleFont());
        g.setColour (t.scale);
        const double ms0 = 1000.0 * view0 / captureRate, ms1 = 1000.0 * view1 / captureRate;
        double step = 1.0;
        for (double st : { 1.0, 2.0, 5.0, 10.0, 20.0, 50.0, 100.0 })
            if ((ms1 - ms0) / st <= 8.0) { step = st; break; }
        for (double ms = std::ceil (ms0 / step) * step; ms <= ms1; ms += step)
        {
            const float x = xOf (ms * captureRate / 1000.0);
            g.drawText (number ((float) ms, 0) + " ms", Rectangle<float> (x - 30.0f, plot.getBottom() + 1.0f, 60.0f, 12.0f), Justification::centred);
        }

        // Legende
        auto legend = plot.withHeight (12.0f).translated (0.0f, 2.0f).reduced (6.0f, 0.0f);
        for (auto [text, c] : { std::pair<String, Colour> { pb::tr ("label.sum"), pc }, { "808", bc }, { "KICK", t.dataKick } })
        {
            const float wTxt = (float) GlyphArrangement::getStringWidthInt (Font (ds::alu::scaleFont()), text) + 18.0f;
            auto cell = legend.removeFromRight (wTxt);
            g.setColour (c);
            g.fillRect (cell.getX(), cell.getCentreY() - 1.0f, 8.0f, 2.0f);
            g.setColour (t.scale);
            g.drawText (text, cell.withTrimmedLeft (11.0f), Justification::centredLeft);
        }
    }

    //--- Kopfzeile ----------------------------------------------------------------------
    void paintHeader (Graphics& g, Rectangle<float> area, const ds::AluTheme& t, Colour pc)
    {
        auto& m = processor.dsp.monitor;
        const Colour bc = t.data808;
        const int kicks = m.kicks.load(), notes = m.bassNotes.load();
        if (kicks != lastKicks)  { lastKicks = kicks;  flash = 1.0f; }
        if (notes != lastNotes)  { lastNotes = notes;  bassFlash = 1.0f; }
        ds::alu::drawLed (g, { area.getX() + 14.0f, area.getY() + 13.0f }, flash > 0.2f, pc, t);
        flash *= 0.82f;

        g.setFont (ds::alu::font (12.0f, ds::Weight::semiBold));
        g.setColour (t.readout);
        const auto text = resultView ? pb::tr ("status.result") : triggerStatus (processor);
        g.drawFittedText (text, Rectangle<float> (area.getX() + 26.0f, area.getY() + 4.0f, viewButton (0).getX() - area.getX() - 34.0f, 18.0f).toNearestInt(),
                          Justification::centredLeft, 1, 0.8f);

        // Ansicht: KURVE / ERGEBNIS als Segment-Reihe (7e)
        ds::alu::drawWell (g, viewButton (0).getUnion (viewButton (1)).expanded (3.0f), 6.0f, t);
        for (int i = 0; i < 2; ++i)
        {
            const bool sel = (i == 1) == resultView;
            pb::spot::drawSegmentKey (g, viewButton (i), pb::tr (i == 0 ? "label.viewCurve" : "label.viewResult"), sel, hoverView == i,
                                     t, pc, true, 9.5f);
        }

        g.setFont (ds::alu::scaleFont());
        const float lx = area.getRight() - 150.0f;
        ds::alu::drawLed (g, { lx + 6.0f, area.getY() + 13.0f }, flash > 0.2f, t.dataKick, t);
        g.setColour (t.scale);
        g.drawText ("KICK", Rectangle<float> (lx + 14.0f, area.getY() + 5.0f, 50.0f, 16.0f), Justification::centredLeft);
        ds::alu::drawLed (g, { lx + 76.0f, area.getY() + 13.0f }, bassFlash > 0.2f || m.bassActive.load(), bc, t);
        g.drawText ("808", Rectangle<float> (lx + 84.0f, area.getY() + 5.0f, 50.0f, 16.0f), Justification::centredLeft);
        bassFlash *= 0.82f;
    }

    KickDuckProcessor& processor;
    bool resultView = false;
    int hoverView = -1;
    Hit hover, drag;
    float scale = 0.1f, resultScale = 0.1f, flash = 0.0f, bassFlash = 0.0f;
    int lastKicks = 0, lastNotes = 0;

    // Ergebnis: Kopie der letzten Aufnahme
    std::vector<float> kick, bass;
    int captureSerial = -1, transition = -1;
    double captureRate = 48000.0, view0 = 0.0, view1 = 1.0;
};

//==============================================================================
/** Auslöser-Wahl: drei große Tasten SYNC / MIDI / AUDIO, die gewählte leuchtet und blinkt bei jedem Auslöser.
    Tooltip erklärt den Modus unter der Maus. */
class TriggerSelector : public Component, public TooltipClient
{
public:
    explicit TriggerSelector (KickDuckProcessor& p) : processor (p) {}

    void paint (Graphics& g) override
    {
        const auto& t = themeOf (*this);
        const auto pc = colourOf (*this);
        const int selected = processor.settings().trigger;
        const int kicks = processor.dsp.monitor.kicks.load();
        if (kicks != lastKicks)
        {
            lastKicks = kicks;
            flash = 1.0f;
        }
        // Segment-Reihe in einer Mulde (7e): gewählt = gedrückt + Text in pc; beim Auslösen glimmt die gewählte Taste
        static const char* labels[] = { "SYNC", "MIDI", "AUDIO" };
        ds::alu::drawWell (g, getLocalBounds().toFloat().withTrimmedBottom (1.0f), 7.0f, t);
        for (int i = 0; i < 3; ++i)
        {
            const bool on = i == selected;
            const bool lit = on && (flash > 0.2f || selected == KickDuckDsp::triggerSync);
            pb::spot::drawSegmentKey (g, cell (i), labels[i], on, i == hover, t, lit ? pc : pc.withMultipliedBrightness (0.85f));
        }
        flash *= 0.8f;
    }

    void mouseMove (const MouseEvent& e) override { setHover (cellAt (e.position)); }
    void mouseExit (const MouseEvent&) override   { setHover (-1); }

    void mouseDown (const MouseEvent& e) override
    {
        if (const int i = cellAt (e.position); i >= 0)
            processor.setFromUi ("trigger", (float) i);
        repaint();
    }

    String getTooltip() override
    {
        switch (cellAt (getMouseXYRelative().toFloat()))
        {
            case 0: return pb::tr ("tip.trigger.sync", rateNames[processor.settings().rate]);
            case 1: return pb::tr ("tip.trigger.midi");
            case 2: return pb::tr ("tip.trigger.audio");
            default: return {};
        }
    }

private:
    Rectangle<float> cell (int i) const
    {
        constexpr float gap = 4.0f;
        const auto r = getLocalBounds().toFloat().reduced (3.0f);
        const float w = (r.getWidth() - 2.0f * gap) / 3.0f;
        return { r.getX() + (float) i * (w + gap), r.getY(), w, r.getHeight() };
    }

    int cellAt (Point<float> p) const { for (int i = 0; i < 3; ++i) if (cell (i).contains (p)) return i; return -1; }
    void setHover (int i) { if (i != hover) { hover = i; repaint(); } }

    KickDuckProcessor& processor;
    int hover = -1, lastKicks = 0;
    float flash = 0.0f;
};

//==============================================================================
/** 16 Vorlagen und die eigene Kurve als Kacheln (2 x 9), dazu eine Taste "als eigene Kurve übernehmen"; darüber Pfeile:
    äußere blättern durch die Kurven, innere verschieben die Kurve (1 %, mit Umschalt 5 %). */
class ShapeView : public pb::Display, public TooltipClient
{
public:
    explicit ShapeView (KickDuckProcessor& p) : processor (p) {}

    void paintContent (Graphics& g, Rectangle<float>, const ds::AluTheme& t, Colour pc) override
    {
        const auto s = processor.settings();

        for (int b = 0; b < 4; ++b)
        {
            const auto cell = arrowCell (b);
            const bool hot = b == hoverArrow;
            g.setColour (hot ? t.cellFillOn : t.cellFill);
            g.fillRoundedRectangle (cell, 5.0f);
            g.setColour (t.gridStrong);
            g.drawRoundedRectangle (cell.reduced (0.5f), 5.0f, 1.0f);
            const auto icon = cell.withSizeKeepingCentre (14.0f, 14.0f);
            const auto colour = hot ? t.readout : t.scale;
            if (b == 0 || b == 3)
            {
                // Dreieck: Kurve wechseln
                Path tri;
                const float dir = b == 0 ? -1.0f : 1.0f, cx = icon.getCentreX(), cy = icon.getCentreY();
                tri.addTriangle (cx + dir * 6.0f, cy, cx - dir * 5.0f, cy - 6.5f, cx - dir * 5.0f, cy + 6.5f);
                g.setColour (colour);
                g.fillPath (tri);
            }
            else
                ds::drawIcon (g, b == 1 ? ds::Icon::chevronLeft : ds::Icon::chevronRight, icon, colour);
        }

        // Mitte: Name der Kurve und Versatz
        const auto mid = Rectangle<float> (arrowCell (1).getRight() + 8.0f, arrowCell (1).getY(), arrowCell (2).getX() - arrowCell (1).getRight() - 16.0f, arrowCell (1).getHeight());
        g.setColour (t.readout);
        g.setFont (ds::alu::font (13.0f, ds::Weight::semiBold));
        g.drawText (String (s.shapeIndex + 1) + "  " + pb::tr (shapeKeys[s.shapeIndex]), mid.withTrimmedRight (mid.getWidth() * 0.5f), Justification::centredLeft);
        g.setFont (ds::alu::scaleFont());
        g.setColour (t.scale);
        g.drawText (pb::tr ("label.offset", signedPercent (s.shift)), mid.withTrimmedLeft (mid.getWidth() * 0.5f), Justification::centredRight);

        for (int i = 0; i < numChoices; ++i)
        {
            const auto cell = tileCell (i);
            const bool selected = i == s.shapeIndex, hot = i == hoverTile;
            g.setColour (selected ? t.cellFillOn : (hot ? t.cellFill.brighter (0.4f) : t.cellFill));
            g.fillRoundedRectangle (cell, 5.0f);
            g.setColour (selected ? pc : t.gridStrong);
            const float border = selected ? 1.5f : 1.0f;
            g.drawRoundedRectangle (cell.reduced (border * 0.5f), 5.0f, border);

            const auto r = cell.reduced (9.0f, 8.0f);
            Path p;
            for (int k = 0; k <= 40; ++k)
            {
                const float x = (float) k / 40.0f;
                const float y = i == kickduck::customShape ? kickduck::evalCurve (s.custom, x) : kickduck::shape (i, x);
                const Point<float> pt (r.getX() + r.getWidth() * x, r.getBottom() - r.getHeight() * y);
                if (k == 0) p.startNewSubPath (pt); else p.lineTo (pt);
            }
            if (selected)
                ds::alu::strokeGlow (g, p, pc, 2.0f, 2.0f);
            else
            {
                g.setColour (hot ? t.readout : t.scale);
                g.strokePath (p, PathStrokeType (1.5f, PathStrokeType::curved, PathStrokeType::rounded));
            }
        }

        // Übernehmen-Taste: gewählte Vorlage als Startpunkt der eigenen Kurve
        {
            const auto cell = tileCell (numChoices);
            const bool hot = hoverTile == numChoices;
            g.setColour (hot ? t.cellFillOn : t.cellFill);
            g.fillRoundedRectangle (cell, 5.0f);
            g.setColour (t.gridStrong);
            g.drawRoundedRectangle (cell.reduced (0.5f), 5.0f, 1.0f);
            const auto icon = cell.withSizeKeepingCentre (18.0f, 18.0f).translated (0.0f, -7.0f);
            ds::drawIcon (g, ds::Icon::plus, icon, hot ? t.readout : t.scale);
            g.setFont (ds::alu::scaleFont());
            g.setColour (hot ? t.readout : t.scale);
            g.drawFittedText (pb::tr ("label.makeCustom"), cell.reduced (4.0f).withTrimmedTop (cell.getHeight() * 0.5f).toNearestInt(),
                              Justification::centred, 2, 0.8f);
        }
    }

    void mouseMove (const MouseEvent& e) override
    {
        const int a = arrowAt (e.position), tl = tileAt (e.position);
        if (a != hoverArrow || tl != hoverTile)
        {
            hoverArrow = a;
            hoverTile = tl;
            repaint();
        }
    }

    void mouseExit (const MouseEvent&) override { hoverArrow = hoverTile = -1; repaint(); }

    void mouseDown (const MouseEvent& e) override
    {
        const auto s = processor.settings();
        if (const int tl = tileAt (e.position); tl == numChoices)
        {
            // Vorlage übernehmen (bei schon eigener Kurve bleibt sie, wie sie ist)
            if (s.shapeIndex != kickduck::customShape)
                processor.writeCurve (kickduck::presetAsCurve (s.shapeIndex));
            processor.setFromUi ("shape", (float) kickduck::customShape);
        }
        else if (tl >= 0)
            processor.setFromUi ("shape", (float) tl);
        else if (const int a = arrowAt (e.position); a >= 0)
        {
            if (a == 0 || a == 3)
                processor.setFromUi ("shape", (float) ((s.shapeIndex + (a == 0 ? numChoices - 1 : 1)) % numChoices));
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
            return pb::tr ("tip.tile", tl + 1, pb::tr (shapeKeys[tl]));
        return {};
    }

private:
    static constexpr float pad = 10.0f, rowH = 28.0f, gap = 6.0f, arrowW = 56.0f;

    Rectangle<float> inner() const { return wellArea().reduced (pad); }

    Rectangle<float> arrowCell (int b) const
    {
        const auto r = inner();
        const float x = b == 0 ? r.getX() : b == 1 ? r.getX() + arrowW + gap : b == 2 ? r.getRight() - 2.0f * arrowW - gap : r.getRight() - arrowW;
        return { x, r.getY(), arrowW, rowH };
    }

    Rectangle<float> tileCell (int i) const
    {
        const auto r = inner().withTrimmedTop (rowH + gap);
        const float w = (r.getWidth() - 8.0f * gap) / 9.0f, h = (r.getHeight() - gap) / 2.0f;
        return { r.getX() + (float) (i % 9) * (w + gap), r.getY() + (float) (i / 9) * (h + gap), w, h };
    }

    int arrowAt (Point<float> p) const { for (int b = 0; b < 4; ++b) if (arrowCell (b).contains (p)) return b; return -1; }
    int tileAt (Point<float> p) const { for (int i = 0; i <= numChoices; ++i) if (tileCell (i).contains (p)) return i; return -1; }   // numChoices = Übernehmen-Taste

    KickDuckProcessor& processor;
    int hoverArrow = -1, hoverTile = -1;
};

//==============================================================================
/** Auto-Polarität: Zustand, Modus (808 ausrichten / Verschmelzen), was korrigiert wurde und ein Bild des Übergangs.
    Ausrichten: tiefe Wellen von Kick, 808 und Summe mit/ohne Korrektur, Balken = Übereinstimmung.
    Verschmelzen: Bassbereich ±60 ms um den Übergabepunkt vorher (Kick + geduckte 808) und nachher.
    Klick auf die Modus-Tasten wählt den Modus, Klick sonst schaltet die Funktion an/aus. */
class PolarityView : public pb::Display, public SettableTooltipClient
{
public:
    explicit PolarityView (KickDuckProcessor& p) : processor (p)
    {
        pb::setTooltipKey (*this, "tip.polarity");
    }

    void paintContent (Graphics& g, Rectangle<float> area, const ds::AluTheme& t, Colour pc) override
    {
        auto& m = processor.dsp.monitor;
        const auto s = processor.settings();
        const bool on = s.autoPolarity, merge = s.polarityMode == KickDuckDsp::modeMerge;
        const int state = m.polarityState.load();
        auto r = area.reduced (12.0f, 8.0f);

        // Kopf: LED, Name, Zustand
        ds::alu::drawLed (g, { r.getX() + 4.0f, r.getY() + 7.0f }, on, pc, t);
        g.setFont (ds::alu::captionFont());
        g.setColour (on ? t.readout : t.scale);
        g.drawText (pb::tr ("label.autopol"), Rectangle<float> (r.getX() + 14.0f, r.getY(), 140.0f, 14.0f), Justification::centredLeft);
        static const char* statusKeys[] = { "pol.off", "pol.noSidechain", "pol.listening", "pol.noBass", "pol.inPhase", "pol.corrected" };
        String status = pb::tr (statusKeys[jlimit (0, 5, state)]);
        if (on && merge && s.trigger != KickDuckDsp::triggerAudio)
            status = pb::tr ("pol.needsAudio");
        else if (on && merge && state == KickDuckDsp::polCorrected)
            status = pb::tr ("pol.merged");
        g.setFont (ds::alu::scaleFont());
        g.setColour (state == KickDuckDsp::polCorrected && on ? pc : t.scale);
        g.drawText (status, Rectangle<float> (r.getRight() - 150.0f, r.getY(), 150.0f, 14.0f), Justification::centredRight);
        r.removeFromTop (19.0f);

        // Modus-Tasten als Segment-Reihe (7e)
        ds::alu::drawWell (g, modeCell (0).getUnion (modeCell (1)).expanded (3.0f), 6.0f, t);
        for (int i = 0; i < 2; ++i)
            pb::spot::drawSegmentKey (g, modeCell (i), pb::tr (i == 0 ? "choice.polMode.align" : "choice.polMode.merge"),
                                     (i == 1) == merge, false, t, pc, true, 9.5f);
        r.removeFromTop (modeCell (0).getHeight() + 7.0f);

        // Was gerade korrigiert wird
        const bool measured = on && (state == KickDuckDsp::polCorrected || state == KickDuckDsp::polInPhase);
        g.setFont (ds::alu::font (12.5f, ds::Weight::semiBold, true));
        g.setColour (measured ? t.readout : t.scale.withAlpha (0.6f));
        String what;
        if (merge)
        {
            what = pb::tr ("pol.mergeInfo", number (m.mergeKickHz.load(), 0), number (m.mergeBassHz.load(), 0));
            const float ms = m.mergePhaseMs.load();
            what << "  ·  " << ds::alu::withRealMinus ((ms > 0.0f ? "+" : "") + number (ms, 1) + " ms");
        }
        else
        {
            const float ms = m.shiftMs.load();
            what = pb::tr (m.polarity.load() < 0 ? "pol.flipped" : "pol.normal");
            what << "  ·  " << ds::alu::withRealMinus ((ms > 0.0f ? "+" : "") + number (ms, 2) + " ms");
        }
        g.drawFittedText (what, r.removeFromTop (17.0f).toNearestInt(), Justification::centredLeft, 1, 0.85f);
        r.removeFromTop (4.0f);

        auto bottom = r.removeFromBottom (merge ? 26.0f : 28.0f);
        r.removeFromBottom (5.0f);
        if (merge)
        {
            drawMergeScope (g, r, t, pc, on && m.mergeValid.load());
            g.setFont (ds::alu::scaleFont());
            g.setColour (t.scale);
            g.drawFittedText (pb::tr ("pol.mergeHint"), bottom.toNearestInt(), Justification::centredLeft, 2);
            return;
        }

        drawAlignScope (g, r, t, pc, on && m.scopeValid.load());
        auto bar = [&] (float y, const String& label, float value, bool accent)
        {
            g.setFont (ds::alu::scaleFont());
            g.setColour (t.scale);
            g.drawText (label, Rectangle<float> (bottom.getX(), y, 44.0f, 10.0f), Justification::centredLeft);
            const auto track = Rectangle<float> (bottom.getX() + 48.0f, y + 2.0f, bottom.getWidth() - 48.0f, 6.0f);
            g.setColour (t.ledOff);
            g.fillRoundedRectangle (track, 3.0f);
            g.setColour (t.gridStrong);
            g.drawVerticalLine (roundToInt (track.getCentreX()), track.getY() - 1.0f, track.getBottom() + 1.0f);
            if (! measured)
                return;
            const float v = jlimit (-1.0f, 1.0f, value), cx = track.getCentreX(), x = cx + v * track.getWidth() * 0.5f;
            g.setColour (v < 0.0f ? t.negative : (accent ? pc : t.scale));
            g.fillRoundedRectangle (Rectangle<float> (jmin (cx, x), track.getY(), std::abs (x - cx), track.getHeight()), 3.0f);
        };
        bar (bottom.getY(), pb::tr ("label.without"), m.matchBefore.load(), false);
        bar (bottom.getY() + 15.0f, pb::tr ("label.with"), m.matchAfter.load(), true);
    }

    void mouseDown (const MouseEvent& e) override
    {
        for (int i = 0; i < 2; ++i)
            if (modeCell (i).contains (e.position))
            {
                processor.setFromUi ("polMode", (float) i);
                if (processor.param ("autopol") < 0.5f)
                    processor.setFromUi ("autopol", 1.0f);
                return;
            }
        processor.setFromUi ("autopol", processor.param ("autopol") > 0.5f ? 0.0f : 1.0f);
    }

private:
    Rectangle<float> modeCell (int i) const
    {
        const auto r = wellArea().reduced (15.0f, 8.0f).withTrimmedTop (20.0f);
        const float w = (r.getWidth() - 4.0f) * 0.5f;
        return { r.getX() + (float) i * (w + 4.0f), r.getY(), w, 17.0f };
    }

    static void frame (Graphics& g, Rectangle<float> r, const ds::AluTheme& t)
    {
        g.setColour (t.grid);
        g.drawRoundedRectangle (r, 4.0f, 1.0f);
        g.drawHorizontalLine (roundToInt (r.getCentreY()), r.getX() + 1.0f, r.getRight() - 1.0f);
    }

    static void empty (Graphics& g, Rectangle<float> r, const ds::AluTheme& t)
    {
        g.setFont (ds::alu::scaleFont());
        g.setColour (t.scale.withAlpha (0.7f));
        g.drawFittedText (pb::tr ("pol.scopeEmpty"), r.reduced (8.0f).toNearestInt(), Justification::centred, 2);
    }

    template <typename Fn>
    static Path line (Rectangle<float> plot, float half, int pts, Fn value)
    {
        Path p;
        for (int i = 0; i < pts; ++i)
        {
            const Point<float> pt (plot.getX() + plot.getWidth() * (float) i / (float) (pts - 1), plot.getCentreY() - value (i) * half);
            if (i == 0) p.startNewSubPath (pt); else p.lineTo (pt);
        }
        return p;
    }

    static void legend (Graphics& g, Rectangle<float> r, const ds::AluTheme& t, const std::vector<std::pair<String, Colour>>& items)
    {
        g.setFont (ds::alu::scaleFont());
        auto row = r.reduced (6.0f, 3.0f).removeFromTop (12.0f);
        for (auto it = items.rbegin(); it != items.rend(); ++it)
        {
            const float w = (float) GlyphArrangement::getStringWidthInt (Font (ds::alu::scaleFont()), it->first) + 18.0f;
            auto cellArea = row.removeFromRight (w);
            g.setColour (it->second);
            g.fillRect (cellArea.getX(), cellArea.getCentreY() - 1.0f, 8.0f, 2.0f);
            g.setColour (t.scale);
            g.drawText (it->first, cellArea.withTrimmedLeft (11.0f), Justification::centredLeft);
        }
    }

    void drawMergeScope (Graphics& g, Rectangle<float> r, const ds::AluTheme& t, Colour pc, bool valid)
    {
        frame (g, r, t);
        if (! valid)
        {
            empty (g, r, t);
            return;
        }
        auto& m = processor.dsp.monitor;
        constexpr int pts = KickDuckDsp::Monitor::scopePoints;
        float top = 1.0e-4f;
        for (int i = 0; i < pts; ++i)
            top = jmax (top, std::abs (m.mergeBefore[(size_t) i].load()), std::abs (m.mergeAfter[(size_t) i].load()));
        const auto plot = r.reduced (4.0f, 4.0f).withTrimmedTop (14.0f);
        const float half = plot.getHeight() * 0.5f / top;

        // Übergabepunkt in der Mitte
        g.setColour (pc.withAlpha (0.45f));
        g.drawVerticalLine (roundToInt (plot.getCentreX()), plot.getY(), plot.getBottom());
        g.setColour (t.negative.withAlpha (0.6f));
        g.strokePath (line (plot, half, pts, [&] (int i) { return m.mergeBefore[(size_t) i].load(); }), PathStrokeType (1.0f));
        g.setColour (t.readout);
        g.strokePath (line (plot, half, pts, [&] (int i) { return m.mergeAfter[(size_t) i].load(); }),
                      PathStrokeType (1.8f, PathStrokeType::curved, PathStrokeType::rounded));
        legend (g, r, t, { { pb::tr ("label.before"), t.negative }, { pb::tr ("label.after"), t.readout } });
    }

    void drawAlignScope (Graphics& g, Rectangle<float> r, const ds::AluTheme& t, Colour pc, bool valid)
    {
        frame (g, r, t);
        if (! valid)
        {
            empty (g, r, t);
            return;
        }
        auto& m = processor.dsp.monitor;
        constexpr int pts = KickDuckDsp::Monitor::scopePoints;
        float top = 1.0e-4f;
        for (int i = 0; i < pts; ++i)
        {
            const float k = m.scopeKick[(size_t) i].load();
            top = jmax (top, std::abs (k + m.scopeBass[(size_t) i].load()), std::abs (k + m.scopeBassRaw[(size_t) i].load()));
        }
        const auto plot = r.reduced (4.0f, 4.0f).withTrimmedTop (14.0f);
        const float half = plot.getHeight() * 0.5f / top;
        const auto kick = [&] (int i) { return m.scopeKick[(size_t) i].load(); };
        const auto bass = [&] (int i) { return m.scopeBass[(size_t) i].load(); };
        g.setColour (pc.withAlpha (0.55f));
        g.strokePath (line (plot, half, pts, kick), PathStrokeType (1.0f));
        g.setColour (t.data808.withAlpha (0.55f));
        g.strokePath (line (plot, half, pts, bass), PathStrokeType (1.0f));
        g.setColour (t.negative.withAlpha (0.55f));
        g.strokePath (line (plot, half, pts, [&] (int i) { return kick (i) + m.scopeBassRaw[(size_t) i].load(); }), PathStrokeType (1.0f));
        g.setColour (t.readout);
        g.strokePath (line (plot, half, pts, [&] (int i) { return kick (i) + bass (i); }),
                      PathStrokeType (1.8f, PathStrokeType::curved, PathStrokeType::rounded));
        legend (g, r, t, { { "KICK", pc }, { "808", t.data808 }, { pb::tr ("label.sum"), t.readout } });
    }

    KickDuckProcessor& processor;
};

//==============================================================================
/** Kopfhörer-Taste: Band solo abhören. */
class ListenButton : public Button
{
public:
    ListenButton() : Button ("listen")
    {
        setClickingTogglesState (true);
        pb::setTooltipKey (*this, "tip.listen");
    }

    void paintButton (Graphics& g, bool over, bool down) override
    {
        const auto& t = themeOf (*this);
        const auto r = getLocalBounds().toFloat().reduced (1.0f);
        ds::alu::drawRaised (g, r, 6.0f, t, down || getToggleState() ? ds::alu::State::pressed : (over ? ds::alu::State::hover : ds::alu::State::normal));
        ds::drawIcon (g, ds::Icon::headphones, r.withSizeKeepingCentre (16.0f, 16.0f), getToggleState() ? colourOf (*this) : t.textLabel);
    }
};

//==============================================================================
/** Gesamte Anzeige: links Auslöser (mit Loop), großer Mix-Regler, Band und Auto-Polarität, rechts Signal mit Kurve
    und die Kurvenwahl. */
class KickDuckView : public Component, private Timer, private pb::i18n::Listener
{
public:
    explicit KickDuckView (KickDuckProcessor& p)
        : processor (p), wave (p), shapes (p), polarity (p), trigger (p),
          loopButton (p.params, "loop", "param.loop"), bandButton (p.params, "band", "param.band"),
          mixAttachment (p.params, "mix", mix),
          listenAttachment (p.params, "listen", listenButton),
          hzAttachment (p.params, "bandHz", bandHz),
          rate (p, "rate"), shift (p, "shift"), autopol (p.params, "autopol", "param.autopol")
    {
        pb::spot::keyTexts (autopol, "param.autopol", "tip.polarity");
        mix.setSliderStyle (Slider::RotaryHorizontalVerticalDrag);
        mix.setRotaryParameters (ds::aluMetrics::rotaryStart, ds::aluMetrics::rotaryEnd, true);
        mix.setTextBoxStyle (Slider::NoTextBox, false, 0, 0);
        ds::alu::setFunction (mix, ds::alu::Function::mix);   // großer Mix-Regler: Dry-Bogen hell, Wet pc, D/W (7e)
        pb::setTooltipKey (mix, "tip.mix");
        if (auto* prm = p.params.getParameter ("mix"))
            mix.setDoubleClickReturnValue (true, (double) prm->convertFrom0to1 (prm->getDefaultValue()));
        mix.onValueChange = [this] { repaint (knobArea); };

        pb::setTextKey (loopButton, "param.loop");
        pb::setTooltipKey (loopButton, "tip.loop");
        pb::setTextKey (bandButton, "param.band");
        pb::setTooltipKey (bandButton, "tip.band");
        ds::alu::setMini (bandHz);   // Schieberegler als Mini-Slider-Bahn mit Füllung pc (7e), Wert in eigener Mulde daneben
        bandHz.onValueChange = [this] { repaint (hzReadout); };
        pb::setTooltipKey (bandHz, "tip.bandHz");
        bandHz.setDoubleClickReturnValue (true, 120.0);

        for (auto* c : std::initializer_list<Component*> { &wave, &shapes, &polarity, &trigger, &loopButton, &mix, &bandButton, &listenButton, &bandHz,
                                                         &rate, &shift, &autopol })
            addAndMakeVisible (c);
        startTimerHz (30);
        updateEnablement();
    }

    void paint (Graphics& g) override
    {
        const auto& t = themeOf (*this);
        g.setFont (ds::alu::captionFont());
        ds::alu::drawEngraved (g, pb::tr ("label.trigger"), triggerTitle.toFloat(), Justification::centredLeft, t.textLabel, t);
        ds::alu::drawEngraved (g, "MIX", titleArea.toFloat(), Justification::centred, t.textLabel, t);
        g.setFont (ds::alu::font (24.0f, ds::Weight::extraBold, true));
        ds::alu::drawEngraved (g, String (roundToInt (mix.getValue() * 100.0)) + " %", readoutArea.toFloat(), Justification::centred, t.textTitle, t);
        g.setFont (ds::alu::captionFont());
        ds::alu::drawEngraved (g, pb::tr ("label.bandFreq"), hzTitleArea.toFloat(), Justification::centredLeft, t.textLabel, t);
        {
            ds::alu::ScopedFade fade (g, ! bandHz.isEnabled());
            ds::alu::drawReadout (g, hzReadout.toFloat(), bandHz.getTextFromValue (bandHz.getValue()), t);
        }
    }

    void resized() override
    {
        if (pb::spot::placeBelowHead (*this))
            return;
        auto r = getLocalBounds();
        pb::spot::layoutRow (r.removeFromBottom (ds::aluMetrics::rowH),
                            { pb::spot::column (rate), pb::spot::column (shift), pb::spot::flat (autopol, 24) });
        r.removeFromBottom (ds::aluMetrics::displayGapBottom);
        auto left = r.removeFromLeft (300);
        r.removeFromLeft (16);

        // Auslöser: Überschrift, drei Tasten, Loop daneben (nur bei Sync aktiv)
        triggerTitle = left.removeFromTop (16);
        auto row = left.removeFromTop (32);
        const int loopW = jmax (88, GlyphArrangement::getStringWidthInt (Font (ds::alu::captionFont()), pb::tr ("param.loop").toUpperCase()) + 56);
        loopButton.setBounds (row.removeFromRight (loopW));
        row.removeFromRight (8);
        trigger.setBounds (row);
        left.removeFromTop (12);

        titleArea = left.removeFromTop (16);
        knobArea = left.removeFromTop (130);
        readoutArea = left.removeFromTop (30);
        // großer Regler: normaler Alu-Regler (80 px), vergrößert gezeichnet
        constexpr int base = 80;
        const float k = (float) knobArea.getHeight() / (float) base;
        mix.setBounds (0, 0, base, base);
        mix.setTransform (AffineTransform::scale (k).translated ((float) knobArea.getCentreX() - base * k * 0.5f, (float) knobArea.getY()));

        left.removeFromTop (6);
        auto bandRow = left.removeFromTop (32);
        bandButton.setBounds (bandRow.removeFromLeft (92));
        bandRow.removeFromLeft (8);
        listenButton.setBounds (bandRow.removeFromLeft (36));
        bandRow.removeFromLeft (14);
        hzTitleArea = bandRow;
        left.removeFromTop (2);
        {
            auto hzRow = left.removeFromTop (30);
            hzReadout = hzRow.removeFromRight (72).withSizeKeepingCentre (72, ds::aluMetrics::readoutH + 2);
            hzRow.removeFromRight (10);
            bandHz.setBounds (hzRow.withSizeKeepingCentre (hzRow.getWidth(), ds::aluMetrics::miniTrackH));
        }
        left.removeFromTop (8);
        polarity.setBounds (left);

        const int waveH = roundToInt ((float) r.getHeight() * 0.6f);
        wave.setBounds (r.removeFromTop (waveH));
        r.removeFromTop (10);
        shapes.setBounds (r);
    }

private:
    void updateEnablement()
    {
        const bool band = processor.param ("band") > 0.5f;
        listenButton.setEnabled (band);
        bandHz.setEnabled (band);
        loopButton.setEnabled (roundToInt (processor.param ("trigger")) == KickDuckDsp::triggerSync);
    }

    void languageChanged() override
    {
        rate.updateTexts();
        shift.updateTexts();
        resized();
        repaint();
    }

    void timerCallback() override
    {
        updateEnablement();
        wave.refreshCapture();
        wave.repaint();
        polarity.repaint();
        shapes.repaint();
        trigger.repaint();
    }

    KickDuckProcessor& processor;
    WaveView wave;
    ShapeView shapes;
    PolarityView polarity;
    TriggerSelector trigger;
    Slider mix, bandHz;
    pb::FlatKey loopButton, bandButton;
    ListenButton listenButton;
    AudioProcessorValueTreeState::SliderAttachment mixAttachment;
    AudioProcessorValueTreeState::ButtonAttachment listenAttachment;
    AudioProcessorValueTreeState::SliderAttachment hzAttachment;
    Rectangle<int> triggerTitle, titleArea, knobArea, readoutArea, hzTitleArea, hzReadout;
    pb::ParamControl rate, shift;
    pb::FlatKey autopol;
};

std::unique_ptr<Component> KickDuckProcessor::createDisplay()
{
    if (SystemStats::getEnvironmentVariable ("PB_DEMO", {}).isNotEmpty())
        runDemo();
    return std::make_unique<KickDuckView> (*this);
}

AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new KickDuckProcessor(); }
