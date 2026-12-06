#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>
#include <array>
#include <atomic>
#include <vector>

/** Kurvenformen von FH Kick Duck: x = Position im Durchlauf 0..1, Ergebnis = Pegel 0..1 (0 = ganz geduckt). */
namespace kickduck
{
    constexpr int numShapes = 16;
    float shape (int index, float x) noexcept;

    /** Eigene Kurve: bis zu 8 Punkte (x aufsteigend, erster bei 0, letzter bei 1), je Abschnitt eine Biegung
        (-1..1, 0 = gerade; positiv = erst langsam, dann schnell). Index customShape in der Kurvenwahl. */
    constexpr int customShape = numShapes;
    constexpr int maxCurvePoints = 8;
    struct CurvePoint
    {
        float x = 0.0f, y = 0.0f, bend = 0.0f;   // bend gilt für den Abschnitt bis zum nächsten Punkt
        bool operator== (const CurvePoint& o) const noexcept { return x == o.x && y == o.y && bend == o.bend; }
    };
    struct Curve
    {
        std::array<CurvePoint, maxCurvePoints> p {};
        int n = 2;
        bool operator== (const Curve& o) const noexcept;
    };
    float bendSegment (float u, float bend) noexcept;           // 0..1 -> 0..1 mit Biegung
    float evalCurve (const Curve&, float x) noexcept;
    Curve presetAsCurve (int shapeIndex);                       // Vorlage als Startpunkt (8 Punkte)

    /** Länge eines Durchlaufs in Vierteln: 1/8, 1/4, 1/2, 1/1. */
    constexpr int numRates = 4;
    double rateBeats (int rateIndex) noexcept;
}

/** DSP von FH Kick Duck - ohne JUCE-Processor, damit der Test ihn direkt messen kann.

    Ducking: Eine Kurve (16 Formen, verschiebbar) senkt den Pegel bei jedem Auslöser ab und lässt ihn im Takt
    (1/8 .. 1/1) wieder kommen. Auslöser: Songtempo (SYNC), MIDI-Note-On (MIDI) oder Kick-Erkennung am
    Sidechain - ohne Sidechain am Eingang selbst (AUDIO). Loop wirkt nur bei SYNC (jeder Durchlauf vs. einmal pro
    Takt); bei MIDI und AUDIO läuft die Kurve je Auslöser genau einmal. Band: nur unterhalb der Grenzfrequenz
    ducken (Linkwitz-Riley, Summe phasenrichtig), Abhören = nur das Band.

    Kick/808-Erkennung (Anzeige, AUDIO): Einsätze am Sidechain sind Kicks (sofort ausgelöst). Ohne Sidechain wird
    jeder Einsatz am Eingang 3 ms lang angehört: Tiefe Energie mit Anteil über 250 Hz (Schlag/Klick, hoher Anfang
    der Tonhöhe) = Kick -> löst aus; fast nur Tiefe = 808/Bass -> löst nicht aus; kaum Tiefe (Hi-Hat) = ignoriert.
    808-Noten am Eingang (Tiefpass 150 Hz) werden gezählt und als eigene Spur angezeigt.

    Auto-Polarität: Kick am Sidechain, Bass/808 am Eingang. Nach jeder Kick wird im Bassbereich (Tiefpass 150 Hz)
    gemessen, wie die tiefen Wellen der Kick und der (geduckte) Bass im Übergang zusammenpassen
    (Kreuzkorrelation, gewichtet mit der Duck-Kurve = genau der hörbare Überlapp). Gewählt wird die Polarität und
    ein Zeitversatz bis ±5 ms, bei dem sich beide addieren statt auslöschen. Umgeschaltet wird nur zu Beginn einer
    Kurve (Bass ganz unten) mit 8 ms Überblendung - kein Knacks, kein Sprung im Übergang. Die Korrektur wirkt auf
    das ganze Eingangssignal (Polarität + Zeit), damit keine Frequenzweiche Löcher in den Bass reißt.
    Latenz: 5 ms, solange Auto-Polarität an ist, sonst 0.

    Übergang "Verschmelzen" (Auto-Polarität, Modus merge, Auslöser AUDIO): Die Tiefen der Kick (bis 500 Hz,
    Linkwitz-Riley) kommen aus diesem Plugin - auf der Kick-Spur werden sie entfernt. Nach jeder Kick wird mit 80 ms
    Vorlauf der Übergabepunkt gesucht (die ausklingende Kick fällt unter die geduckte 808). Die letzten 60 ms des
    Kick-Ausklangs vor diesem Punkt werden als Sinus nachgebildet, der mit der Phase und Tonhöhe der Kick beginnt
    und gleitend bei Tonhöhe, Phase und Pegel der 808 ankommt. Die 808 selbst wird nie verändert (sie ist oft
    gepitcht oder spielt andere Noten, die Kick bleibt gleich) - nur der Kick-Ausklang passt sich jeder 808-Note
    an. Ab dem Übergabepunkt übernimmt die echte 808 in einer Periode.
    Bis dahin ist die 808 im Bassbereich stumm - kein Überlapp, keine Auslöschung, kein Knick. Über 500 Hz bleibt
    alles wie im normalen Ducking. Latenz in diesem Modus: 80 ms. */
class KickDuckDsp
{
public:
    enum Trigger { triggerSync = 0, triggerMidi, triggerAudio };
    enum PolarityMode { modeAlign = 0, modeMerge };

    struct Settings
    {
        float depth = 1.0f;          // Mix: Ducking-Tiefe 0..1
        int rate = 1;                // 0 = 1/8, 1 = 1/4, 2 = 1/2, 3 = 1/1
        int trigger = triggerSync;
        bool loop = true;
        int shapeIndex = 0;
        float shift = 0.0f;          // Versatz der Kurve, -0.5..0.5 der Länge
        bool band = false;
        float bandHz = 120.0f;
        bool listen = false;         // nur das Band hören (mit Band)
        bool autoPolarity = false;
        int polarityMode = modeAlign;  // Auto-Polarität: 808 ausrichten oder Kick-Ausklang in die 808 verschmelzen
        kickduck::Curve custom;        // eigene Kurve (shapeIndex == kickduck::customShape)
    };

    struct Transport
    {
        bool playing = false;
        double bpm = 120.0;
        double ppq = 0.0;            // Position am Blockanfang (Viertel)
        double barStartPpq = 0.0;    // Anfang des laufenden Takts
        double barBeats = 4.0;       // Taktlänge in Vierteln
    };

    void prepare (double sampleRate, int maxBlockSize, int numChannels);
    void reset();

    /** Verarbeitet 'main' an Ort und Stelle. sidechain und midi dürfen fehlen (nullptr). */
    void process (juce::AudioBuffer<float>& main, const juce::AudioBuffer<float>* sidechain,
                  const juce::MidiBuffer* midi, const Settings&, const Transport&);

    /** Latenz, die dem Host gemeldet wird (Auto-Polarität an: 5 ms, sonst 0). */
    int getLatencySamples() const noexcept    { return latency; }
    int getMaxShiftSamples() const noexcept   { return maxShift; }
    static int latencyFor (bool autoPolarity, double sampleRate, int mode = modeAlign) noexcept
    {
        return autoPolarity ? juce::roundToInt ((mode == modeMerge ? 0.08 : 0.005) * sampleRate) : 0;
    }

    /** Pegel der Kurve (1 = unverändert) an einer Position im Durchlauf - wie im DSP, auch für die Anzeige. */
    static float curveLevel (int shapeIndex, float shift, float phase, bool looping, const kickduck::Curve* custom = nullptr) noexcept;

    /** Letzter aufgenommener Durchlauf (Ergebnis-Ansicht): Kick und 808 so, wie sie herauskommen (mono, Ausgangszeit,
        ab Kurvenbeginn). Nur für die Anzeige - der Audio-Thread schreibt abwechselnd in zwei Puffer. */
    struct Capture
    {
        const float* kick = nullptr;
        const float* bass = nullptr;
        int length = 0, transition = -1, serial = 0;   // transition: Übergabepunkt (Verschmelzen), sonst -1
        double sampleRate = 44100.0;
    };
    bool getCapture (Capture&) const noexcept;

    //--- für Anzeige und Test (Audio-Thread schreibt, Editor liest) -------------------
    enum PolarityState { polOff = 0, polNoSidechain, polListening, polNoBass, polInPhase, polCorrected };

    enum EventKind { eventNone = 0, eventKick, eventBass };
    enum KickSource { sourceSidechain = 0, sourceInput };

    struct Monitor
    {
        static constexpr int bins = 480, scopePoints = 200;
        // Wellenform eines Durchlaufs (vorzeichenbehaftet, kleinster/größter Wert je Spalte):
        // Eingang vor dem Ducking, Ausgang und Kick am Sidechain
        std::array<std::atomic<float>, bins> inMin {}, inMax {}, outMin {}, outMax {}, kickMin {}, kickMax {};
        std::array<std::atomic<int>, bins> marks {};                     // erkannter Einsatz je Spalte (EventKind)
        std::atomic<int> bassNotes { 0 };           // erkannte 808/Bass-Noten
        std::atomic<int> ignored { 0 };             // Einsätze ohne Bass (z.B. Hi-Hat), ohne Sidechain ignoriert
        std::atomic<int> lastEvent { eventNone };   // zuletzt erkannt
        std::atomic<bool> bassActive { false };     // 808/Bass klingt gerade
        std::atomic<int> kickSource { sourceSidechain };

        // Übergang Kick -> 808 der letzten Messung (Bassbereich): Kick, 808 ohne und mit Korrektur (mit Duck-Kurve)
        std::array<std::atomic<float>, scopePoints> scopeKick {}, scopeBassRaw {}, scopeBass {};
        std::atomic<bool> scopeValid { false };
        std::atomic<float> scopeMs { 0.0f };        // Länge des Ausschnitts

        std::atomic<float> phase { 1.0f };          // Abspielkopf 0..1
        std::atomic<float> gain { 1.0f };           // aktuelle Absenkung (1 = keine)
        std::atomic<int> kicks { 0 };               // Zähler gestarteter Kurven
        std::atomic<bool> sidechainActive { false };
        std::atomic<int> polarityState { polOff };
        std::atomic<int> polarity { 1 };            // +1 / -1
        std::atomic<float> shiftMs { 0.0f };        // Zeitversatz der Korrektur
        std::atomic<float> matchBefore { 0.0f };    // Übereinstimmung im Übergang ohne Korrektur (-1..1)
        std::atomic<float> matchAfter { 0.0f };     // mit gewählter Korrektur

        // Verschmelzen: Bassbereich um den Übergabepunkt (±60 ms) vorher (Kick + geduckte 808) und nachher
        std::array<std::atomic<float>, scopePoints> mergeBefore {}, mergeAfter {};
        std::atomic<bool> mergeValid { false };
        std::atomic<int> merges { 0 }, mergeMissed { 0 };
        std::atomic<float> mergeKickHz { 0.0f }, mergeBassHz { 0.0f }, mergePhaseMs { 0.0f };
    };

    Monitor monitor;

    /** Für Tests: angewendete Korrektur. */
    int getAppliedPolarity() const noexcept     { return tapB.sign; }
    int getAppliedShift() const noexcept        { return tapB.delay - latency; }

private:
    struct Tap { int delay = 0; int sign = 1; };

    void scheduleTrigger (juce::int64 at) noexcept;
    void startCurve() noexcept;
    bool detectKick (float magnitude) noexcept;
    bool detectBassNote (float lowMagnitude) noexcept;
    void finishClassify (int trigger) noexcept;
    void markEvent (int kind, bool inBin) noexcept;
    void analyse() noexcept;

    // Verschmelzen
    struct MergePlan
    {
        juce::int64 t0 = 0, ts = 0, tx = 0, end = 0;   // Kick, Beginn Nachbildung, Übergabe, Ende (Eingangszeit)
        bool valid = false, captured = false;

        double fk = 0, fb = 0, slopeW = 0, phiK = 0, phiX = 0, delta = 0, ak = 0, ax = 0, w = 1, xLen = 1;
    };
    void mergeInput (float scMono, float bassLow, bool kickOnset, const Settings&, double phasePerSample) noexcept;
    void mergeOutput (juce::int64 tau, float g, float& kickPart, float& keep) noexcept;
    void planMerge (juce::int64 t0, juce::int64 tx, float gAtTx) noexcept;
    bool lastUpCrossings (const std::vector<float>& ring, juce::int64 from, juce::int64 to, double& c1, double& c2, bool one = false) const noexcept;
    double oscAt (const MergePlan&, juce::int64 tau, float g) const noexcept;
    void captureMerge (MergePlan&) noexcept;
    void setTarget (Tap) noexcept;
    float readTap (int channel, const Tap&) const noexcept;

    double sampleRate = 44100.0;
    int numChannels = 2;
    int maxShift = 240, latency = 0;
    bool autoPolarityOn = false;
    int polarityModeNow = modeAlign;

    // Verschmelzen (Ringe in Eingangszeit)
    bool mergeOn = false;
    std::vector<float> mKickLow, mKickFund, mBassFund, mKickEnv, mBassEnv, mBefore, mAfter, mScRaw;
    juce::int64 mMask = 0;
    std::array<MergePlan, 4> plans;
    int numPlans = 0;
    bool searching = false;
    juce::int64 searchT0 = 0, searchTx = -1;
    float searchGx = 1.0f;
    float kickEnvIn = 0.0f;
    juce::dsp::LinkwitzRileyFilter<float> mergeXover, kickXover;
    std::array<float, 2> mergeLowCh {};

    // Verzögerung des Hauptsignals (Latenz + Korrektur), zwei Abgriffe mit Überblendung
    juce::AudioBuffer<float> delayBuffer;
    int delayMask = 0, writePos = 0;
    Tap tapA, tapB;              // A = vorher, B = jetzt; xfade läuft von 0 (A) nach 1 (B)
    float xfade = 1.0f, xfadeStep = 0.0f;
    bool pendingValid = false;
    Tap pending;
    Tap chosen;                  // Ergebnis der Messung (+1, 0)

    // Kurve
    juce::int64 clock = 0;
    std::array<juce::int64, 32> triggers {};
    int numTriggers = 0;
    bool curveActive = false;
    double curvePhase = 1.0, lastSyncPhase = 0.0;
    bool syncRunning = false;
    float gainNow = 1.0f, slewDown = 0.0f, slewUp = 0.0f;
    juce::SmoothedValue<float> depthSmooth { 1.0f }, bandMix { 0.0f }, listenMix { 0.0f };
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Multiplicative> bandHzSmooth { 120.0f };

    // Kick-Erkennung
    float detSlow = 0.0f, detEnv = 0.0f, detPeak = 0.0f, detSlowCoef = 0.0f, detEnvCoef = 0.0f, detPeakCoef = 0.0f;
    bool detArmed = true;
    int detSince = 0, detMinGap = 0;

    // Kick oder 808? (ohne Sidechain: 3 ms nach dem Einsatz entschieden)
    int clsLen = 0, clsCount = 0;
    juce::int64 clsOnset = 0;
    double clsHi = 0.0, clsLo = 0.0, clsAll = 0.0;

    // 808-Noten am Eingang
    float bassDetEnv = 0.0f, bassDetSlow = 0.0f, bassDetRelease = 0.0f, bassDetSlowCoef = 0.0f;
    bool bassDetArmed = true;
    int bassDetSince = 0, bassDetMinGap = 0;

    // Band
    juce::dsp::LinkwitzRileyFilter<float> crossover;
    float lastCrossoverHz = -1.0f;

    // Auto-Polarität: Bassbereich, auf 1/8 heruntergetastet
    struct Biquad
    {
        float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        void setLowPass (double sr, double hz, double q) noexcept;
        void setHighPass (double sr, double hz, double q) noexcept;
        float process (float x) noexcept { const float y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return y; }
        void reset() noexcept { z1 = z2 = 0.0f; }
    };
    static constexpr int decimation = 8, ringSize = 8192, maxLags = 64;
    std::array<Biquad, 2> kickLow, bassLow, bassDet, kickFund;
    Biquad clsHigh, clsLow;
    std::vector<float> kickRing, bassRing, gainRing;
    int decimCount = 0;
    juce::int64 decimClock = 0;
    juce::int64 analyseOnset = -1;
    int windowLen = 0, lagRange = 0;
    std::array<float, 2 * maxLags + 1> corrAvg {};
    bool corrValid = false;
    float sidechainEnv = 0.0f, bassEnv = 0.0f, envCoef = 0.0f;
    int sidechainHold = 0;

    // Anzeige
    std::vector<float> kickDisplayDelay;
    int kickDisplayPos = 0;
    int lastBin = -1, binMark = eventNone;
    float binInMin = 0, binInMax = 0, binOutMin = 0, binOutMax = 0, binKickMin = 0, binKickMax = 0;

    // Ergebnis-Ansicht: Aufnahme je Durchlauf, zwei Puffer im Wechsel
    std::array<std::vector<float>, 2> capKick, capBass;
    std::array<int, 2> capLength { 0, 0 }, capTransition { -1, -1 };
    std::atomic<int> capReady { -1 }, capSerial { 0 };
    int capWrite = 0, capPos = -1, capMax = 0;
    bool mergeHitTx = false;
    void finishCapture() noexcept;
};
