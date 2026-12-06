#include "KickDuckDsp.h"

using namespace juce;

//==============================================================================
namespace kickduck
{
    namespace
    {
        float smooth (float t) noexcept
        {
            t = jlimit (0.0f, 1.0f, t);
            return t * t * (3.0f - 2.0f * t);
        }
    }

    float shape (int index, float x) noexcept
    {
        x = jlimit (0.0f, 1.0f, x);
        float y = 1.0f;
        switch (jlimit (0, numShapes - 1, index))
        {
            case 0:  y = smooth (x); break;                                                     // Weich
            case 1:  y = x; break;                                                              // Linear
            case 2:  y = 1.0f - (1.0f - x) * (1.0f - x) * (1.0f - x); break;                    // Schnell
            case 3:  y = (1.0f - std::exp (-10.0f * x)) / (1.0f - std::exp (-10.0f)); break;   // Sehr schnell
            case 4:  y = x * x; break;                                                          // Langsam
            case 5:  y = x * x * x; break;                                                      // Sehr langsam
            case 6:  y = smooth ((x - 0.35f) / 0.65f); break;                                   // Spät
            case 7:  { const float u = jmin (1.0f, jmax (0.0f, x - 0.2f) / 0.3f);              // Halten
                       y = 1.0f - (1.0f - u) * (1.0f - u); break; }
            case 8:  y = smooth ((x - 0.45f) / 0.1f); break;                                    // Stufe
            case 9:  y = jmin (1.0f, x / 0.5f); break;                                          // Kante
            case 10: y = std::sin (MathConstants<float>::pi * x); break;                        // Atmen
            case 11: y = smooth (x / 0.45f) * (1.0f - smooth ((x - 0.75f) / 0.25f)); break;     // Pumpe
            case 12: y = smooth (x < 0.5f ? 2.0f * x : 2.0f * x - 1.0f); break;                 // Doppelt
            case 13: y = smooth (x) + 0.12f * std::sin (3.0f * MathConstants<float>::pi * x) * (1.0f - x); break; // Welle
            case 14: y = x < 0.7f ? x / 0.7f : (1.0f - x) / 0.3f; break;                        // Spitze
            case 15: y = 1.0f - smooth (x); break;                                              // Umgekehrt
            default: break;
        }
        return jlimit (0.0f, 1.0f, y);
    }

    bool Curve::operator== (const Curve& o) const noexcept
    {
        if (n != o.n)
            return false;
        for (int i = 0; i < n; ++i)
            if (! (p[(size_t) i] == o.p[(size_t) i]))
                return false;
        return true;
    }

    float bendSegment (float u, float bend) noexcept
    {
        u = jlimit (0.0f, 1.0f, u);
        const float k = 6.0f * jlimit (-1.0f, 1.0f, bend);
        if (std::abs (k) < 1.0e-3f)
            return u;
        return (std::exp (k * u) - 1.0f) / (std::exp (k) - 1.0f);
    }

    float evalCurve (const Curve& c, float x) noexcept
    {
        const int n = jlimit (2, maxCurvePoints, c.n);
        x = jlimit (0.0f, 1.0f, x);
        if (x <= c.p[0].x)
            return jlimit (0.0f, 1.0f, c.p[0].y);
        for (int i = 0; i < n - 1; ++i)
        {
            const auto& a = c.p[(size_t) i];
            const auto& b = c.p[(size_t) i + 1];
            if (x <= b.x || i == n - 2)
            {
                const float u = b.x > a.x ? (x - a.x) / (b.x - a.x) : 1.0f;
                return jlimit (0.0f, 1.0f, a.y + (b.y - a.y) * bendSegment (u, a.bend));
            }
        }
        return jlimit (0.0f, 1.0f, c.p[(size_t) n - 1].y);
    }

    Curve presetAsCurve (int shapeIndex)
    {
        Curve c;
        c.n = maxCurvePoints;
        for (int i = 0; i < maxCurvePoints; ++i)
        {
            const float x = (float) i / (float) (maxCurvePoints - 1);
            c.p[(size_t) i] = { x, shape (shapeIndex, x), 0.0f };
        }
        return c;
    }

    double rateBeats (int rateIndex) noexcept
    {
        constexpr double beats[numRates] = { 0.5, 1.0, 2.0, 4.0 };
        return beats[jlimit (0, numRates - 1, rateIndex)];
    }
}

//==============================================================================
void KickDuckDsp::Biquad::setLowPass (double sr, double hz, double q) noexcept
{
    const double w0 = MathConstants<double>::twoPi * hz / sr, c = std::cos (w0), alpha = std::sin (w0) / (2.0 * q);
    const double a0 = 1.0 + alpha;
    b0 = (float) ((1.0 - c) * 0.5 / a0);
    b1 = (float) ((1.0 - c) / a0);
    b2 = b0;
    a1 = (float) (-2.0 * c / a0);
    a2 = (float) ((1.0 - alpha) / a0);
}

void KickDuckDsp::Biquad::setHighPass (double sr, double hz, double q) noexcept
{
    const double w0 = MathConstants<double>::twoPi * hz / sr, c = std::cos (w0), alpha = std::sin (w0) / (2.0 * q);
    const double a0 = 1.0 + alpha;
    b0 = (float) ((1.0 + c) * 0.5 / a0);
    b1 = (float) (-(1.0 + c) / a0);
    b2 = b0;
    a1 = (float) (-2.0 * c / a0);
    a2 = (float) ((1.0 - alpha) / a0);
}

float KickDuckDsp::curveLevel (int shapeIndex, float shift, float phase, bool looping, const kickduck::Curve* custom) noexcept
{
    float x = phase - shift;
    x = looping ? x - std::floor (x) : jlimit (0.0f, 1.0f, x);
    if (shapeIndex == kickduck::customShape)
        return custom != nullptr ? kickduck::evalCurve (*custom, x) : x;
    return kickduck::shape (shapeIndex, x);
}

bool KickDuckDsp::getCapture (Capture& c) const noexcept
{
    const int slot = capReady.load();
    if (slot < 0)
        return false;
    c.kick = capKick[(size_t) slot].data();
    c.bass = capBass[(size_t) slot].data();
    c.length = capLength[(size_t) slot];
    c.transition = capTransition[(size_t) slot];
    c.serial = capSerial.load();
    c.sampleRate = sampleRate;
    return c.length > 0;
}

void KickDuckDsp::finishCapture() noexcept
{
    if (capPos <= 0)
    {
        capPos = -1;
        return;
    }
    capLength[(size_t) capWrite] = capPos;
    capReady = capWrite;
    ++capSerial;
    capWrite ^= 1;
    capPos = -1;
}

void KickDuckDsp::prepare (double sr, int maxBlockSize, int channels)
{
    sampleRate = sr;
    numChannels = jlimit (1, 2, channels);
    maxShift = latencyFor (true, sr);

    int size = 1;
    while (size < latencyFor (true, sr, modeMerge) + 2 * maxShift + 16)
        size <<= 1;

    // Verschmelzen: Ringe für 0,4 s Eingangszeit
    int mSize = 1;
    while (mSize < roundToInt (0.4 * sr))
        mSize <<= 1;
    for (auto* v : { &mKickLow, &mKickFund, &mBassFund, &mKickEnv, &mBassEnv, &mBefore, &mAfter, &mScRaw })
        v->assign ((size_t) mSize, 0.0f);
    mMask = mSize - 1;
    capMax = roundToInt (0.5 * sr);
    for (auto* v : { &capKick[0], &capKick[1], &capBass[0], &capBass[1] })
        v->assign ((size_t) capMax, 0.0f);
    for (auto& f : kickFund)
        f.setLowPass (sr, 150.0, MathConstants<double>::sqrt2 * 0.5);
    for (auto* x : { &mergeXover, &kickXover })
    {
        x->setType (dsp::LinkwitzRileyFilterType::lowpass);
        x->setCutoffFrequency (500.0f);
    }
    mergeXover.prepare ({ sr, (uint32) jmax (1, maxBlockSize), (uint32) numChannels });
    kickXover.prepare ({ sr, (uint32) jmax (1, maxBlockSize), 1 });
    delayBuffer.setSize (numChannels, size);
    delayMask = size - 1;
    kickDisplayDelay.assign ((size_t) size, 0.0f);

    clsLen = jmax (8, roundToInt (0.003 * sr));
    clsHigh.setHighPass (sr, 250.0, MathConstants<double>::sqrt2 * 0.5);
    clsLow.setLowPass (sr, 160.0, MathConstants<double>::sqrt2 * 0.5);
    for (auto& f : bassDet)
        f.setLowPass (sr, 150.0, MathConstants<double>::sqrt2 * 0.5);
    bassDetRelease = (float) std::exp (-1.0 / (0.03 * sr));
    bassDetSlowCoef = (float) (1.0 - std::exp (-1.0 / (0.06 * sr)));
    bassDetMinGap = roundToInt (0.08 * sr);

    slewDown = (float) (1.0 / (0.001 * sr));   // ganz nach unten in 1 ms
    slewUp = (float) (1.0 / (0.002 * sr));     // Sprünge nach oben in 2 ms

    depthSmooth.reset (sr, 0.02);
    bandMix.reset (sr, 0.02);
    listenMix.reset (sr, 0.02);
    bandHzSmooth.reset (sr, 0.05);

    detSlowCoef = (float) (1.0 - std::exp (-1.0 / (0.03 * sr)));
    detMinGap = roundToInt (0.05 * sr);
    envCoef = (float) (1.0 - std::exp (-1.0 / (0.2 * sr)));

    crossover.setType (dsp::LinkwitzRileyFilterType::lowpass);
    crossover.prepare ({ sr, (uint32) jmax (1, maxBlockSize), (uint32) numChannels });

    for (auto* f : { &kickLow[0], &kickLow[1], &bassLow[0], &bassLow[1] })
        f->setLowPass (sr, 150.0, MathConstants<double>::sqrt2 * 0.5);
    kickRing.assign (ringSize, 0.0f);
    bassRing.assign (ringSize, 0.0f);
    gainRing.assign (ringSize, 1.0f);
    windowLen = roundToInt (0.16 * sr / decimation);
    lagRange = jmin (maxLags, maxShift / decimation);

    reset();
}

void KickDuckDsp::reset()
{
    delayBuffer.clear();
    writePos = 0;
    tapA = tapB = { latency, 1 };
    xfade = 1.0f;
    pendingValid = false;
    chosen = { 0, 1 };

    clock = 0;
    numTriggers = 0;
    curveActive = false;
    curvePhase = 1.0;
    syncRunning = false;
    lastSyncPhase = 0.0;
    gainNow = 1.0f;

    detSlow = 0.0f;
    detArmed = true;
    detSince = 0;

    crossover.reset();
    lastCrossoverHz = -1.0f;

    for (auto* f : { &kickLow[0], &kickLow[1], &bassLow[0], &bassLow[1] })
        f->reset();
    std::fill (kickRing.begin(), kickRing.end(), 0.0f);
    std::fill (bassRing.begin(), bassRing.end(), 0.0f);
    std::fill (gainRing.begin(), gainRing.end(), 1.0f);
    decimCount = 0;
    decimClock = 0;
    analyseOnset = -1;
    corrValid = false;
    sidechainEnv = bassEnv = 0.0f;
    sidechainHold = 0;

    clsCount = 0;
    clsHi = clsLo = clsAll = 0.0;
    clsHigh.reset();
    clsLow.reset();
    for (auto& f : bassDet)
        f.reset();
    bassDetEnv = bassDetSlow = 0.0f;
    bassDetArmed = true;
    bassDetSince = 0;

    for (auto* v : { &mKickLow, &mKickFund, &mBassFund, &mKickEnv, &mBassEnv, &mBefore, &mAfter, &mScRaw })
        std::fill (v->begin(), v->end(), 0.0f);
    for (auto& f : kickFund)
        f.reset();
    mergeXover.reset();
    kickXover.reset();
    numPlans = 0;
    searching = false;
    searchTx = -1;
    kickEnvIn = 0.0f;
    mergeLowCh = {};
    monitor.mergeValid = false;
    capPos = -1;
    capReady = -1;
    capWrite = 0;
    capLength = { 0, 0 };
    capTransition = { -1, -1 };

    std::fill (kickDisplayDelay.begin(), kickDisplayDelay.end(), 0.0f);
    kickDisplayPos = 0;
    lastBin = -1;
    binMark = eventNone;
    binInMin = binInMax = binOutMin = binOutMax = binKickMin = binKickMax = 0.0f;
    monitor.scopeValid = false;
    monitor.polarity = 1;
    monitor.shiftMs = 0.0f;
    monitor.matchBefore = monitor.matchAfter = 0.0f;
}

//==============================================================================
void KickDuckDsp::scheduleTrigger (int64 at) noexcept
{
    if (numTriggers < (int) triggers.size())
        triggers[(size_t) numTriggers++] = at;
}

void KickDuckDsp::startCurve() noexcept
{
    curveActive = true;
    curvePhase = 0.0;
    ++monitor.kicks;

    // Ergebnis-Ansicht: laufende Aufnahme abschließen, neue beginnen
    finishCapture();
    capPos = 0;
    capTransition[(size_t) capWrite] = -1;

    // neue Korrektur nur hier: die Kurve beginnt ganz unten, der Bass ist (fast) still
    if (pendingValid)
    {
        setTarget (pending);
        pendingValid = false;
    }
}

void KickDuckDsp::setTarget (Tap t) noexcept
{
    if (t.delay == tapB.delay && t.sign == tapB.sign)
        return;
    tapA = tapB;
    tapB = t;
    xfade = 0.0f;
    xfadeStep = (float) (1.0 / (0.008 * sampleRate));   // 8 ms
}

float KickDuckDsp::readTap (int channel, const Tap& t) const noexcept
{
    return (float) t.sign * delayBuffer.getSample (channel, (writePos - t.delay) & delayMask);
}

bool KickDuckDsp::detectKick (float a) noexcept
{
    // Einsatz: über -36 dBFS und deutlich lauter als der Mittelwert der letzten ~30 ms (eine laufende Kick oder ein
    // tiefer Bass erreicht höchstens das 1,6-Fache ihres Mittelwerts). Danach mindestens 50 ms Pause.
    bool onset = false;
    if (! detArmed && ++detSince > detMinGap)
        detArmed = true;
    if (detArmed && a > 0.0158f && a > 3.0f * detSlow + 1.0e-4f)
    {
        onset = true;
        detArmed = false;
        detSince = 0;
    }
    detSlow += detSlowCoef * (a - detSlow);
    return onset;
}

bool KickDuckDsp::detectBassNote (float a) noexcept
{
    // Hüllkurve des Bassbereichs (Spitze, 30 ms Rückfall) gegen ihren Mittelwert (60 ms): neue Note = Sprung aus der
    // Stille oder deutlich über das bisher Klingende. Mindestens 80 ms zwischen zwei Noten.
    bassDetEnv = jmax (a, bassDetEnv * bassDetRelease);
    bool onset = false;
    if (! bassDetArmed && ++bassDetSince > bassDetMinGap)
        bassDetArmed = true;
    if (bassDetArmed && bassDetEnv > 0.01f && bassDetEnv > 2.5f * bassDetSlow + 1.0e-4f)
    {
        onset = true;
        bassDetArmed = false;
        bassDetSince = 0;
    }
    bassDetSlow += bassDetSlowCoef * (bassDetEnv - bassDetSlow);
    return onset;
}

void KickDuckDsp::markEvent (int kind, bool inBin) noexcept
{
    monitor.lastEvent = kind;
    if (kind == eventBass)
        ++monitor.bassNotes;
    if (inBin && curveActive)
        binMark = jmax (binMark, kind);   // Kick hat Vorrang vor 808 in derselben Spalte
}

void KickDuckDsp::finishClassify (int trigger) noexcept
{
    // Kick: tiefe Energie UND Anteil über 250 Hz (Schlag, Klick, hoher Anfang der Tonhöhe).
    // 808/Bass: fast nur Tiefe. Kaum Tiefe (Hi-Hat, Snare-Rascheln): ignoriert.
    const bool hasLow = clsLo > 0.1 * clsAll;
    if (hasLow && clsHi >= 0.15 * clsLo)
    {
        if (trigger == triggerAudio)
            scheduleTrigger (jmax (clsOnset + latency, clock + 1));
        markEvent (eventKick, trigger != triggerAudio);
    }
    else if (hasLow)
        markEvent (eventBass, true);
    else
        ++monitor.ignored;
}

//==============================================================================
void KickDuckDsp::analyse() noexcept
{
    constexpr int mask = ringSize - 1;
    const int64 u0 = analyseOnset;
    analyseOnset = -1;
    const int D = lagRange;

    double ek = 0.0, eb = 0.0;
    std::array<double, 2 * maxLags + 1> corr {};
    for (int k = 0; k < windowLen; ++k)
    {
        const int64 u = u0 + k;
        const float kv = kickRing[(size_t) (u & mask)];
        const float gv = gainRing[(size_t) (u & mask)];
        const float bv = bassRing[(size_t) (u & mask)] * gv;
        ek += (double) kv * kv;
        eb += (double) bv * bv;
        for (int d = -D; d <= D; ++d)
            corr[(size_t) (d + D)] += (double) kv * bassRing[(size_t) ((u - d) & mask)] * gv;
    }

    const double floorEnergy = 1.0e-7 * windowLen;
    if (ek < floorEnergy)
        return;                                   // keine tiefe Kick in diesem Fenster
    if (eb < floorEnergy)
    {
        monitor.polarityState = polNoBass;        // Bass im Übergang (fast) still - nichts zu tun
        return;
    }

    const double norm = 1.0 / std::sqrt (ek * eb);
    for (int i = 0; i <= 2 * D; ++i)
    {
        const float rho = (float) jlimit (-1.0, 1.0, corr[(size_t) i] * norm);
        corrAvg[(size_t) i] = corrValid ? 0.5f * corrAvg[(size_t) i] + 0.5f * rho : rho;
    }
    corrValid = true;

    // beste Polarität/Versatz; kleine Versätze bevorzugt, umgeschaltet erst bei deutlichem Gewinn (kein Flattern)
    auto score = [&] (int sign, int d) { return (float) sign * corrAvg[(size_t) (d + D)] - 0.08f * (float) std::abs (d) / (float) jmax (1, D); };
    int bestSign = 1, bestD = 0;
    float best = score (1, 0);
    for (int d = -D; d <= D; ++d)
        for (int sign : { 1, -1 })
            if (score (sign, d) > best)
            {
                best = score (sign, d);
                bestSign = sign;
                bestD = d;
            }

    const int currentD = jlimit (-D, D, chosen.delay / decimation);
    if (best > score (chosen.sign, currentD) + 0.05f)
        chosen = { bestD * decimation, bestSign };

    const int chosenD = jlimit (-D, D, chosen.delay / decimation);
    monitor.matchBefore = corrAvg[(size_t) D];
    monitor.matchAfter = (float) chosen.sign * corrAvg[(size_t) (chosenD + D)];
    monitor.polarity = chosen.sign;
    monitor.shiftMs = (float) (1000.0 * chosen.delay / sampleRate);
    monitor.polarityState = (chosen.sign == 1 && chosen.delay == 0) ? polInPhase : polCorrected;

    // Bild des Übergangs: tiefe Wellen von Kick und 808 (mit Duck-Kurve), 808 ohne und mit gewählter Korrektur
    constexpr int pts = Monitor::scopePoints;
    for (int p = 0; p < pts; ++p)
    {
        const int64 u = u0 + (int64) p * windowLen / pts;
        const float gv = gainRing[(size_t) (u & mask)];
        monitor.scopeKick[(size_t) p] = kickRing[(size_t) (u & mask)];
        monitor.scopeBassRaw[(size_t) p] = bassRing[(size_t) (u & mask)] * gv;
        monitor.scopeBass[(size_t) p] = (float) chosen.sign * bassRing[(size_t) ((u - chosenD) & mask)] * gv;
    }
    monitor.scopeMs = (float) (1000.0 * windowLen * decimation / sampleRate);
    monitor.scopeValid = true;

    const Tap target { latency + jlimit (-maxShift, maxShift, chosen.delay), chosen.sign };
    if (target.delay != tapB.delay || target.sign != tapB.sign)
    {
        pending = target;
        pendingValid = true;
    }
}

//==============================================================================
// Verschmelzen: Kick-Ausklang gleitet in Tonhöhe, Phase und Pegel der 808
namespace
{
    /** Phase (Bogenmaß, negativ = Verzögerung) eines Butterworth-Tiefpasses 2. Ordnung bei f. */
    double butterPhase (double f, double fc)
    {
        const double r = f / fc;
        return -std::atan2 (MathConstants<double>::sqrt2 * r, 1.0 - r * r);
    }

    /** Messfilter (2 x Tiefpass 150 Hz) -> Phase im Bassband (Linkwitz-Riley 500 Hz = 2 x Butterworth 500 Hz). */
    double measuredToTrue (double f) { return -2.0 * butterPhase (f, 150.0); }
    double measuredToBand (double f) { return measuredToTrue (f) + 2.0 * butterPhase (f, 500.0); }

    double wrapPi (double x) { return x - MathConstants<double>::twoPi * std::round (x / MathConstants<double>::twoPi); }
}

bool KickDuckDsp::lastUpCrossings (const std::vector<float>& ring, int64 from, int64 to, double& c1, double& c2, bool one) const noexcept
{
    int found = 0;
    for (int64 j = to; j > from; --j)
    {
        const float a = ring[(size_t) ((j - 1) & mMask)], b = ring[(size_t) (j & mMask)];
        if (a < 0.0f && b >= 0.0f)
        {
            const double c = (double) (j - 1) + (double) (-a / (b - a));
            if (found++ == 0)
            {
                c2 = c;
                if (one)
                    return true;   // nur der letzte Nulldurchgang gesucht
            }
            else
            {
                c1 = c;
                return true;
            }
        }
    }
    return false;
}

void KickDuckDsp::mergeInput (float scMono, float bassLowNow, bool kickOnset, const Settings& s, double phasePerSample) noexcept
{
    const int64 t = clock;
    float lo = 0.0f, hi = 0.0f;
    kickXover.processSample (0, scMono, lo, hi);
    const float kf = kickFund[1].process (kickFund[0].process (scMono));
    kickEnvIn = jmax (std::abs (kf), kickEnvIn * bassDetRelease);
    const auto at = (size_t) (t & mMask);
    mKickLow[at] = lo;
    mScRaw[at] = hi;   // Kick-Höhen (Weiche, wie die Kick-Spur mit Hochpass 500 Hz)
    mKickFund[at] = kf;
    mBassFund[at] = bassLowNow;
    mKickEnv[at] = kickEnvIn;
    mBassEnv[at] = bassDetEnv;

    if (! mergeOn)
        return;

    auto gainAt = [&] (int64 when)
    {
        const double ph = (double) (when - searchT0) * phasePerSample;
        return ph >= 1.0 ? 1.0f : 1.0f - s.depth * (1.0f - curveLevel (s.shapeIndex, s.shift, (float) ph, false, &s.custom));
    };

    if (kickOnset && s.trigger == triggerAudio)
    {
        // Platzhalter: ab der Kick ist die 808 im Bassbereich stumm, bis der Plan steht (oder verworfen wird)
        if (numPlans == (int) plans.size())
        {
            std::move (plans.begin() + 1, plans.end(), plans.begin());
            --numPlans;
        }
        MergePlan p;
        p.t0 = t;
        p.end = std::numeric_limits<int64>::max();   // offen
        plans[(size_t) numPlans++] = p;
        searching = true;
        searchT0 = t;
        searchTx = -1;
    }
    if (! searching)
        return;

    auto giveUp = [&]
    {
        searching = false;
        ++monitor.mergeMissed;
        for (int k = numPlans; --k >= 0;)
            if (plans[(size_t) k].t0 == searchT0)
                plans[(size_t) k].end = clock - latency;   // ab jetzt (Ausgangszeit) kommt die 808 normal zurück
        if (monitor.polarityState.load() != polCorrected)
            monitor.polarityState = polNoBass;
    };

    const int64 since = t - searchT0;
    if (searchTx < 0)
    {
        if ((double) since * phasePerSample >= 1.0 || since > (int64) (0.45 * sampleRate))
        {
            giveUp();
            return;
        }
        // Übergabe: die ausklingende Kick fällt unter die (vorhergesagt) geduckte 808
        if (since > (int64) (0.008 * sampleRate) && bassDetEnv > 0.005f && kickEnvIn <= gainAt (t) * bassDetEnv)
        {
            searchTx = jmax (t, searchT0 + (int64) roundToInt (0.075 * sampleRate));
            searchGx = gainAt (searchTx);
        }
    }
    else if (t >= searchTx + (int64) roundToInt (0.014 * sampleRate))
    {
        searching = false;
        planMerge (searchT0, searchTx, searchGx);
        bool planned = false;
        for (int k = 0; k < numPlans; ++k)
            planned = planned || (plans[(size_t) k].t0 == searchT0 && plans[(size_t) k].valid);
        if (! planned)
        {
            searching = true;   // für giveUp
            giveUp();
        }
    }
}

void KickDuckDsp::planMerge (int64 t0, int64 tx, float gAtTx) noexcept
{
    MergePlan* p = nullptr;
    for (int k = 0; k < numPlans; ++k)
        if (plans[(size_t) k].t0 == t0)
            p = &plans[(size_t) k];
    if (p == nullptr)
        return;

    const double sr = sampleRate;
    const int64 w = roundToInt (0.06 * sr);   // Gleitstrecke: 60 ms (+ 14 ms Messung < 80 ms Vorlauf)
    const int64 ts = tx - w;
    double c1 = 0, c2 = 0, k1 = 0, k2 = 0, k3 = 0, k2b = 0;
    const bool okB = lastUpCrossings (mBassFund, tx - (int64) roundToInt (0.08 * sr), tx + (int64) roundToInt (0.014 * sr), c1, c2);
    const int64 kFrom = jmax (t0, ts - (int64) roundToInt (0.06 * sr));
    const bool okK = lastUpCrossings (mKickFund, kFrom, ts, k2, k3)
                  && lastUpCrossings (mKickFund, kFrom - 1, (int64) std::floor (k2), k1, k2b, true);
    if (! okB || ! okK)
        return;

    // Kick-Tonhöhe bei ts samt ihrer Steigung (die Kick gleitet oft noch): aus den letzten zwei Wellen
    const double fb = sr / (c2 - c1);
    const double f2 = sr / (k3 - k2), f1 = sr / (k2 - k2b);   // k2b = Nulldurchgang direkt vor k2
    const double mid2 = 0.5 * (k2 + k3), mid1 = 0.5 * (k2b + k2);
    const double slope = jlimit (-0.5 * f2 / (double) w, 0.5 * f2 / (double) w, (f2 - f1) / jmax (1.0, mid2 - mid1));   // Hz je Sample
    const double fk = f2 + slope * ((double) ts - mid2), fAtK3 = f2 + slope * (k3 - mid2);
    const double ak = mKickEnv[(size_t) (ts & mMask)], ab = mBassEnv[(size_t) (tx & mMask)];
    if (fb < 25.0 || fb > 250.0 || fk < 25.0 || fk > 250.0 || ak < 1.0e-4 || ab < 1.0e-4)
        return;

    const double twoPi = MathConstants<double>::twoPi;
    const double slopeW = slope * (double) w;                                                    // Steigung je Gleitstrecke
    const double phiB = twoPi * fb * ((double) tx - c2) / sr + measuredToTrue (fb);              // 808 kommt unverändert zurück
    const double phiK = twoPi * 0.5 * (fAtK3 + fk) * ((double) ts - k3) / sr + measuredToBand (fk);   // Kick-Tiefen (Weiche)
    // Phasenweg des Gleitens: Hermite-Verlauf der Tonhöhe (Start fk mit Steigung der Kick, Ende fb flach)
    const double glide = twoPi * ((double) w / sr) * (0.5 * fk + slopeW / 12.0 + 0.5 * fb);

    // Die 808 bleibt unverändert (gepitcht, andere Noten): den Rest der Phase holt allein der Kick-Ausklang auf
    // (höchstens ±180°, auf die ganze Gleitstrecke verteilt)
    const double delta = wrapPi (phiB - phiK - glide);

    p->ts = ts;
    p->tx = tx;
    p->w = (double) w;
    p->fk = fk;
    p->fb = fb;
    p->slopeW = slopeW;
    p->phiK = phiK;
    p->delta = delta;
    p->phiX = phiK + glide + delta;
    p->ak = ak;
    p->ax = jmax (1.0e-5, (double) gAtTx * ab);
    p->xLen = jmax (16.0, std::round (sr / fb));
    p->end = tx + (int64) p->xLen;
    p->valid = true;

    monitor.mergeKickHz = (float) fk;
    monitor.mergeBassHz = (float) fb;
    monitor.mergePhaseMs = (float) (1000.0 * delta / (twoPi * fb));
    ++monitor.merges;
    monitor.polarityState = polCorrected;
}

double KickDuckDsp::oscAt (const MergePlan& p, int64 tau, float g) const noexcept
{
    const double twoPi = MathConstants<double>::twoPi;
    if (tau <= p.tx)
    {
        const double u = jlimit (0.0, 1.0, (double) (tau - p.ts) / p.w);
        // Tonhöhe als kubischer Hermite-Verlauf: Start fk mit der Steigung der Kick, Ende fb ohne Steigung
        const double u2 = u * u, u3 = u2 * u, u4 = u3 * u;
        const double H00 = 0.5 * u4 - u3 + u, H10 = 0.25 * u4 - 2.0 / 3.0 * u3 + 0.5 * u2, H01 = -0.5 * u4 + u3;   // Integrale
        const double E = 3.0 * u2 - 2.0 * u3;     // Integral von 6u(1-u): Phasenkorrektur ohne Frequenzsprung
        const double phi = p.phiK + twoPi * (p.w / sampleRate) * (p.fk * H00 + p.slopeW * H10 + p.fb * H01) + p.delta * E;
        return p.ak * std::pow (p.ax / p.ak, u) * std::sin (phi);
    }
    const double phi = p.phiX + twoPi * p.fb * (double) (tau - p.tx) / sampleRate;
    return (double) g * mBassEnv[(size_t) (tau & mMask)] * std::sin (phi);
}

void KickDuckDsp::mergeOutput (int64 tau, float g, float& kickPart, float& keep) noexcept
{
    const float kickLowNow = mKickLow[(size_t) (tau & mMask)];
    while (numPlans > 1 && plans[1].t0 <= tau)
    {
        std::move (plans.begin() + 1, plans.begin() + numPlans, plans.begin());
        --numPlans;
    }

    kickPart = kickLowNow;
    float c = 1.0f;
    if (numPlans > 0 && plans[0].t0 <= tau)
    {
        auto& p = plans[0];
        const double ramp = 0.002 * sampleRate, back = 0.01 * sampleRate;
        if (! p.valid)
        {
            // offen: 808 stumm; verworfen: ab 'end' in 10 ms zurück
            const double mute = jmin (1.0, (double) (tau - p.t0) / ramp);
            const double ret = tau >= p.end ? jmin (1.0, (double) (tau - p.end) / back) : 0.0;
            c = (float) jmax (1.0 - mute, ret);
        }
        else
        {
            if (tau < p.tx)
            {
                c = (float) (1.0 - jmin (1.0, (double) (tau - p.t0) / ramp));
            }
            else if (tau < p.end)
                c = (float) (0.5 - 0.5 * std::cos (MathConstants<double>::pi * (double) (tau - p.tx) / p.xLen));

            if (tau == p.tx)
                mergeHitTx = true;   // Ergebnis-Ansicht: Übergabepunkt markieren

            if (tau >= p.ts && tau < p.end)
            {
                const auto osc = (float) oscAt (p, tau, g);
                if (tau < p.tx)
                {
                    const float v = (float) jmin (1.0, (double) (tau - p.ts) / (0.004 * sampleRate));
                    kickPart = kickLowNow + v * (osc - kickLowNow);
                }
                else
                    kickPart = osc * (1.0f - c);
            }
            else if (tau >= p.end)
                kickPart = 0.0f;   // Kick-Ausklang ist an die 808 übergeben

            if (! p.captured && tau >= p.tx + (int64) roundToInt (0.06 * sampleRate))
                captureMerge (p);
        }
    }
    keep = c;   // 1 = 808 unverändert, 0 = 808 im Bassbereich stumm (nie gedreht)
}

void KickDuckDsp::captureMerge (MergePlan& p) noexcept
{
    p.captured = true;
    const int64 half = roundToInt (0.06 * sampleRate);
    constexpr int pts = Monitor::scopePoints;
    for (int k = 0; k < pts; ++k)
    {
        const int64 u = p.tx - half + (int64) k * 2 * half / pts;
        monitor.mergeBefore[(size_t) k] = mBefore[(size_t) (u & mMask)];
        monitor.mergeAfter[(size_t) k] = mAfter[(size_t) (u & mMask)];
    }
    monitor.mergeValid = true;
}

//==============================================================================
void KickDuckDsp::process (AudioBuffer<float>& main, const AudioBuffer<float>* sidechain, const MidiBuffer* midi,
                           const Settings& s, const Transport& tr)
{
    const int n = main.getNumSamples();
    const int chans = jmin (main.getNumChannels(), numChannels);
    if (n == 0 || chans == 0)
        return;

    // Auto-Polarität an/aus: Latenz und Abgriff wechseln (überblendet); beim Ausschalten wird neu gelernt
    if (s.autoPolarity != autoPolarityOn || s.polarityMode != polarityModeNow)
    {
        autoPolarityOn = s.autoPolarity;
        polarityModeNow = s.polarityMode;
        mergeOn = autoPolarityOn && polarityModeNow == modeMerge;
        latency = latencyFor (autoPolarityOn, sampleRate, polarityModeNow);
        numPlans = 0;
        searching = false;
        mergeXover.reset();
        mergeLowCh = {};
        monitor.mergeValid = false;
        chosen = { 0, 1 };
        corrValid = false;
        pendingValid = false;
        analyseOnset = -1;
        setTarget ({ latency, 1 });
        monitor.polarity = 1;
        monitor.shiftMs = 0.0f;
        monitor.matchBefore = monitor.matchAfter = 0.0f;
        monitor.scopeValid = false;
    }

    depthSmooth.setTargetValue (jlimit (0.0f, 1.0f, s.depth));
    bandMix.setTargetValue (s.band ? 1.0f : 0.0f);
    listenMix.setTargetValue (s.band && s.listen ? 1.0f : 0.0f);
    bandHzSmooth.setTargetValue (jlimit (20.0f, 2000.0f, s.bandHz));

    const bool hasSidechain = sidechain != nullptr && sidechain->getNumChannels() > 0 && sidechain->getNumSamples() >= n;
    const int scChans = hasSidechain ? jmin (2, sidechain->getNumChannels()) : 0;

    // MIDI: Note-On startet die Kurve (um die Latenz verzögert, damit sie zum Ausgang passt)
    if (midi != nullptr && s.trigger == triggerMidi)
        for (const auto meta : *midi)
            if (meta.getMessage().isNoteOn())
                scheduleTrigger (clock + jlimit (0, n - 1, meta.samplePosition) + latency);

    const double bpm = tr.bpm > 0.0 ? jlimit (20.0, 999.0, tr.bpm) : 120.0;
    const double beatsPerSample = bpm / 60.0 / sampleRate;
    const double lengthBeats = kickduck::rateBeats (s.rate);
    const double phasePerSample = beatsPerSample / lengthBeats;
    const bool syncMode = s.trigger == triggerSync;
    const int holdSamples = roundToInt (2.0 * sampleRate);
    const int gainOffset = latency / decimation;
    constexpr int ringMask = ringSize - 1;

    for (int i = 0; i < n; ++i)
    {
        float scMono = 0.0f;
        for (int ch = 0; ch < scChans; ++ch)
            scMono += sidechain->getSample (ch, i);
        if (scChans > 0)
            scMono /= (float) scChans;

        float inMono = 0.0f;
        for (int ch = 0; ch < chans; ++ch)
            inMono += main.getSample (ch, i);
        inMono /= (float) chans;

        if (std::abs (scMono) > 1.0e-4f)
            sidechainHold = holdSamples;
        else if (sidechainHold > 0)
            --sidechainHold;
        const bool scActive = sidechainHold > 0;

        // Kick-Erkennung: am Sidechain (jeder Einsatz = Kick, sofort), ohne Sidechain am Eingang selbst
        // (Einsatz 3 ms anhören: Kick, 808 oder nichts davon)
        const float source = scActive ? scMono : inMono;
        const float srcHigh = clsHigh.process (source), srcLow = clsLow.process (source);
        if (clsCount > 0)
        {
            if (scActive)
                clsCount = 0;   // Sidechain kam dazu: Einsatz am Eingang verwerfen
            else
            {
                clsHi += (double) srcHigh * srcHigh;
                clsLo += (double) srcLow * srcLow;
                clsAll += (double) source * source;
                if (--clsCount == 0)
                    finishClassify (s.trigger);
            }
        }
        bool scKick = false;
        if (detectKick (std::abs (source)))
        {
            if (scActive)
            {
                scKick = true;
                if (s.trigger == triggerAudio)
                    scheduleTrigger (clock + latency);
                markEvent (eventKick, s.trigger != triggerAudio);
                if (autoPolarityOn && ! mergeOn && analyseOnset < 0)
                    analyseOnset = decimClock;
            }
            else
            {
                clsOnset = clock;
                clsCount = clsLen - 1;
                clsHi = (double) srcHigh * srcHigh;
                clsLo = (double) srcLow * srcLow;
                clsAll = (double) source * source;
            }
        }

        // 808/Bass-Noten am Eingang (mit Sidechain ist der Eingang der Bass; ohne entscheidet die Einsatz-Prüfung)
        const float inLow = bassDet[1].process (bassDet[0].process (inMono));
        if (detectBassNote (std::abs (inLow)) && scActive)
            markEvent (eventBass, true);

        // Verschmelzen: Ringe füllen, Übergabepunkt suchen und planen (Eingangszeit)
        mergeInput (scMono, inLow, scKick, s, phasePerSample);

        // fällige Auslöser
        for (int k = 0; k < numTriggers;)
        {
            if (triggers[(size_t) k] <= clock)
            {
                if (! syncMode)
                    startCurve();
                triggers[(size_t) k] = triggers[(size_t) --numTriggers];
            }
            else
                ++k;
        }

        // Kurve weiterbewegen
        if (syncMode)
        {
            if (tr.playing)
            {
                const double ppq = tr.ppq + (double) (i - latency) * beatsPerSample;   // Position, die gerade ausgegeben wird
                double ph;
                if (s.loop)
                {
                    const double cycles = ppq / lengthBeats;
                    ph = cycles - std::floor (cycles);
                }
                else
                {
                    const double bar = jmax (0.25, tr.barBeats);
                    double rel = std::fmod (ppq - tr.barStartPpq, bar);
                    if (rel < 0.0)
                        rel += bar;
                    ph = jmin (1.0, rel / lengthBeats);
                }
                if (! syncRunning || ph + 1.0e-9 < lastSyncPhase)
                    startCurve();
                syncRunning = true;
                lastSyncPhase = ph;
                curvePhase = ph;
                curveActive = s.loop || ph < 1.0;
            }
            else
            {
                syncRunning = false;
                curveActive = false;
                curvePhase = 1.0;
            }
        }
        else if (curveActive)
        {
            curvePhase += phasePerSample;
            if (curvePhase >= 1.0)
            {
                // MIDI/AUDIO: je Auslöser genau ein Durchlauf (Loop gilt nur für SYNC)
                curveActive = false;
                curvePhase = 1.0;
            }
        }

        const float raw = curveActive ? curveLevel (s.shapeIndex, s.shift, (float) curvePhase, syncMode && s.loop, &s.custom) : 1.0f;
        const float target = 1.0f - depthSmooth.getNextValue() * (1.0f - raw);
        gainNow = target < gainNow ? jmax (target, gainNow - slewDown) : jmin (target, gainNow + slewUp);
        const float g = gainNow;

        // Band-Grenze nachführen
        const float hz = bandHzSmooth.getNextValue();
        if ((i & 15) == 0 && std::abs (hz - lastCrossoverHz) > 0.002f * hz)
        {
            crossover.setCutoffFrequency (hz);
            lastCrossoverHz = hz;
        }
        const float bm = bandMix.getNextValue(), lm = listenMix.getNextValue();

        // Verschmelzen (Ausgangszeit): Kick-Tiefen bzw. Nachbildung, 808-Tiefen stumm/übernehmend
        float kickPart = 0.0f, keep = 1.0f;
        const int64 tau = clock - latency;
        if (mergeOn)
            mergeOutput (tau, g, kickPart, keep);

        // Hauptsignal: Verzögerung (Latenz + Korrektur), Band, Absenkung
        float inSigned = 0.0f, outSigned = 0.0f, lowMono = 0.0f;
        for (int ch = 0; ch < chans; ++ch)
        {
            auto* io = main.getWritePointer (ch);
            delayBuffer.setSample (ch, writePos, io[i]);
            float y = readTap (ch, tapB);
            if (xfade < 1.0f)
                y = readTap (ch, tapA) + xfade * (y - readTap (ch, tapA));
            inSigned += y;

            // Verschmelzen: solange die 808 im Bassbereich stumm ist, nur ihr Anteil über 500 Hz (Weiche);
            // keep = 1 -> das unveränderte Signal (keine Weiche im Weg, 808 bitgenau wie ohne Verschmelzen)
            if (mergeOn)
            {
                float lo = 0.0f, hi = 0.0f;
                mergeXover.processSample (ch, y, lo, hi);
                lowMono += y - hi;
                y = hi + keep * (y - hi);
            }

            float low = 0.0f, high = 0.0f;
            crossover.processSample (ch, y, low, high);

            const float full = y * g;
            const float banded = low * g + high * (1.0f - lm);
            io[i] = full + bm * (banded - full) + kickPart;
            outSigned += io[i];
        }
        if (xfade < 1.0f)
            xfade = jmin (1.0f, xfade + xfadeStep);

        if (mergeOn)
        {
            // Bild vorher/nachher: Kick-Tiefen + geduckte 808 gegen das verschmolzene Ergebnis
            lowMono /= (float) chans;
            const auto at = (size_t) (tau & mMask);
            mBefore[at] = mKickLow[at] + g * lowMono;
            mAfter[at] = kickPart + keep * g * lowMono;
        }

        // Auto-Polarität: Bassbereich von Kick und Bass merken (1/8 Abtastrate), Kurve in Kick-Zeit
        if (autoPolarityOn && ! mergeOn)
        {
            const float kl = kickLow[1].process (kickLow[0].process (scMono));
            const float bl = bassLow[1].process (bassLow[0].process (inMono));
            if (++decimCount >= decimation)
            {
                decimCount = 0;
                kickRing[(size_t) (decimClock & ringMask)] = kl;
                bassRing[(size_t) (decimClock & ringMask)] = bl;
                gainRing[(size_t) ((decimClock - gainOffset) & ringMask)] = g;
                ++decimClock;
                if (analyseOnset >= 0 && decimClock > analyseOnset + windowLen + lagRange + gainOffset + 2)
                    analyse();
            }
        }

        // Anzeige: Spalten eines Durchlaufs (Kick um die Latenz verzögert, damit sie zum Ausgang passt)
        kickDisplayDelay[(size_t) kickDisplayPos] = scMono;
        const float kickShown = kickDisplayDelay[(size_t) ((kickDisplayPos - latency) & delayMask)];
        kickDisplayPos = (kickDisplayPos + 1) & delayMask;
        const float inNow = inSigned / (float) chans, outNow = outSigned / (float) chans;
        if (curveActive)
        {
            const int bin = jlimit (0, Monitor::bins - 1, (int) (curvePhase * Monitor::bins));
            if (bin != lastBin)
            {
                if (lastBin >= 0)
                {
                    const auto b = (size_t) lastBin;
                    monitor.inMin[b] = binInMin;
                    monitor.inMax[b] = binInMax;
                    monitor.outMin[b] = binOutMin;
                    monitor.outMax[b] = binOutMax;
                    monitor.kickMin[b] = binKickMin;
                    monitor.kickMax[b] = binKickMax;
                    monitor.marks[b] = binMark;
                }
                binInMin = binInMax = inNow;
                binOutMin = binOutMax = outNow;
                binKickMin = binKickMax = kickShown;
                binMark = eventNone;
            }
            lastBin = bin;
            binInMin = jmin (binInMin, inNow);
            binInMax = jmax (binInMax, inNow);
            binOutMin = jmin (binOutMin, outNow);
            binOutMax = jmax (binOutMax, outNow);
            binKickMin = jmin (binKickMin, kickShown);
            binKickMax = jmax (binKickMax, kickShown);
        }

        // Ergebnis-Ansicht: Kick und 808 so, wie sie herauskommen (Verschmelzen: Kick-Tiefen kommen von hier,
        // die Kick-Spur trägt nur noch die Höhen)
        if (capPos >= 0)
        {
            const auto at = (size_t) (tau & mMask);
            const float kickOut = mergeOn ? kickPart + mScRaw[at] : kickShown;
            const float bassOut = mergeOn ? outNow - kickPart : outNow;
            capKick[(size_t) capWrite][(size_t) capPos] = kickOut;
            capBass[(size_t) capWrite][(size_t) capPos] = bassOut;
            if (mergeHitTx)
                capTransition[(size_t) capWrite] = capPos;
            if (++capPos >= capMax)
                finishCapture();
        }
        mergeHitTx = false;

        writePos = (writePos + 1) & delayMask;
        sidechainEnv += envCoef * (std::abs (scMono) - sidechainEnv);
        bassEnv += envCoef * (std::abs (inMono) - bassEnv);
        ++clock;
    }

    // Zustand für die Anzeige
    const bool scActive = sidechainHold > 0;
    monitor.phase = curveActive ? (float) curvePhase : 1.0f;
    monitor.gain = gainNow;
    monitor.sidechainActive = scActive;
    monitor.kickSource = scActive ? sourceSidechain : sourceInput;
    monitor.bassActive = bassDetEnv > 0.01f;
    if (! autoPolarityOn)
        monitor.polarityState = polOff;
    else if (! scActive)
        monitor.polarityState = polNoSidechain;
    else if (mergeOn)
    {
        if (monitor.merges.load() == 0 && monitor.polarityState.load() != polNoBass)
            monitor.polarityState = polListening;
    }
    else if (! corrValid && monitor.polarityState.load() != polNoBass)
        monitor.polarityState = polListening;
}
