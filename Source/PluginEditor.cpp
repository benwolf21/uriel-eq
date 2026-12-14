#include "PluginEditor.h"
#include "DSP/UrielCurve.h"
#include "WolfKnob.h"

#include <cstring>

namespace
{
    // ---- KeyTempo "Tron" palette (identical values to KeyTempo) ----
    const juce::Colour tronBg       { 0xff04060c };
    const juce::Colour tronBgEdge   { 0xff071320 };
    const juce::Colour ktRed        { 0xffe85c4f };   // coral red
    const juce::Colour ktRedDim     { 0xff5e241e };
    const juce::Colour ktBlue       { 0xff3aa6dd };   // cyan-blue
    const juce::Colour ktBlueBright { 0xff62d2ff };
    const juce::Colour ktBlueDim    { 0xff1b4257 };
    const juce::Colour ktTeal       { 0xff3f8f8a };   // scope grid
    const juce::Colour valueColour  { 0xffeafcff };
    const juce::Colour labelColour  { 0xff6f96a3 };
    const juce::Colour amber        { 0xffff9a3c };
    const juce::Colour specViolet   { 0xffb388ff };

    // ---- Classic palette ----
    const juce::Colour classicBg    { 0xff26292e };
    const juce::Colour classicPanel { 0xff2f333a };
    const juce::Colour classicLine  { 0xff3d434c };
    const juce::Colour classicText  { 0xffe9ecf0 };
    const juce::Colour classicLabel { 0xff9aa3ad };

    constexpr double kFreqLo = 20.0, kFreqHi = 20000.0;

    juce::Font hudFont (float height, bool bold, float kerning, bool mono = false)
    {
        const auto name = mono ? juce::Font::getDefaultMonospacedFontName()
                               : juce::Font::getDefaultSansSerifFontName();
        return juce::Font (juce::FontOptions (name, height, bold ? juce::Font::bold : juce::Font::plain))
                   .withExtraKerningFactor (kerning);
    }

    // Stroked arc a..b degrees (clockwise, 0 = 12 o'clock).
    void strokeArc (juce::Graphics& g, juce::Point<float> c, float radius,
                    float fromDeg, float toDeg, float thickness)
    {
        juce::Path p;
        p.addCentredArc (c.x, c.y, radius, radius, 0.0f,
                         juce::degreesToRadians (fromDeg), juce::degreesToRadians (toDeg), true);
        g.strokePath (p, juce::PathStrokeType (thickness, juce::PathStrokeType::curved,
                                               juce::PathStrokeType::rounded));
    }

    juce::String freqLabel (double f)
    {
        if (f >= 1000.0)
        {
            const double k = f / 1000.0;
            return (std::abs (k - std::round (k)) < 0.05 ? juce::String (juce::roundToInt (k))
                                                         : juce::String (k, 1)) + "k";
        }
        return juce::String (juce::roundToInt (f));
    }

    juce::uint64 mixHash (juce::uint64 h, double v)
    {
        juce::uint64 bits;
        static_assert (sizeof (bits) == sizeof (v), "");
        std::memcpy (&bits, &v, sizeof (bits));
        h ^= bits + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        return h;
    }

    // Cut/Copy/Paste band clipboard. Static so it lives across editor closes and
    // across plugin instances in the same process (copy in one, paste in another).
    UrielAudioProcessor::Band gBandClipboard;
    bool gBandClipboardValid = false;
}

// ============================== editor ==============================

// Cut slopes in gentle -> brickwall order, for scroll-to-steepen on cut nodes.
const int UrielAudioProcessorEditor::kSlopeOrder[7] = {
    (int) UrielFilterSlope::db6,  (int) UrielFilterSlope::db12, (int) UrielFilterSlope::db24,
    (int) UrielFilterSlope::db36, (int) UrielFilterSlope::db48, (int) UrielFilterSlope::db72,
    (int) UrielFilterSlope::db96
};

UrielAudioProcessorEditor::UrielAudioProcessorEditor (UrielAudioProcessor& p)
    : AudioProcessorEditor (&p), proc (p)
{
    // Log-spaced display grid (20 Hz .. 20 kHz).
    const int n = 256;
    displayFreqs.resize ((size_t) n);
    for (int i = 0; i < n; ++i)
        displayFreqs[(size_t) i] = kFreqLo * std::pow (kFreqHi / kFreqLo, (double) i / (double) (n - 1));
    combinedDb.assign ((size_t) n, 0.0f);
    specDb.assign ((size_t) n, -120.0f);
    perBandDb.assign ((size_t) UrielAudioProcessor::kMaxBands, std::vector<float> ((size_t) n, 0.0f));

    // FFT window (Hann) for the live spectrum.
    fftWindow.resize (2048);
    for (int i = 0; i < 2048; ++i)
        fftWindow[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / 2047.0f);
    fftScratch.assign (2 * 2048, 0.0f);

    // Inline numeric field editor for the floating node HUD (type an exact
    // Hz / dB / Q). Reused across all three fields; repositioned on demand.
    nodeValueEditor.setMultiLine (false, false);
    nodeValueEditor.setJustification (juce::Justification::centred);
    nodeValueEditor.setBorder (juce::BorderSize<int> (1));
    nodeValueEditor.setColour (juce::TextEditor::backgroundColourId,   tronBg.brighter (0.16f));
    nodeValueEditor.setColour (juce::TextEditor::textColourId,         valueColour);
    nodeValueEditor.setColour (juce::TextEditor::outlineColourId,        ktBlue.withAlpha (0.6f));
    nodeValueEditor.setColour (juce::TextEditor::focusedOutlineColourId, ktBlueBright);
    nodeValueEditor.setColour (juce::TextEditor::highlightColourId,      ktBlue.withAlpha (0.35f));
    nodeValueEditor.setInputRestrictions (8, "0123456789.-");
    nodeValueEditor.onReturnKey  = [this] { commitHudEdit(); };
    nodeValueEditor.onEscapeKey  = [this] { hudEditField = -1; nodeValueEditor.setVisible (false); repaint(); };
    nodeValueEditor.onFocusLost  = [this] { commitHudEdit(); };
    addChildComponent (nodeValueEditor);

    setResizable (true, true);
    setResizeLimits (720, 405, 1760, 990);
    if (auto* c = getConstrainer()) c->setFixedAspectRatio (16.0 / 9.0);
    setSize (960, 540);
    startTimerHz (60);
}

UrielAudioProcessorEditor::~UrielAudioProcessorEditor()
{
}

UrielAudioProcessorEditor::UiMode UrielAudioProcessorEditor::mode() const
{
    return proc.getUiMode() == 1 ? UiMode::classic : UiMode::tron;
}

void UrielAudioProcessorEditor::timerCallback()
{
    ++timerTicks;
    if (introTicks < 200) ++introTicks;

    pushSpectrum();
    rebuildCurveIfNeeded();

    const auto m = proc.getMeters();
    const auto ease = [] (float& s, float target, float up, float dn)
    { s += (target > s ? up : dn) * (target - s); };
    ease (inSmooth,  m.inPeakDb,  0.5f, 0.08f);
    ease (outSmooth, m.outPeakDb, 0.5f, 0.08f);
    ease (lufsSmooth, m.lufs,     0.4f, 0.06f);

    // 0..1 activity level from output peak (for the reactive pads/triangles).
    const float lv = juce::jlimit (0.0f, 1.0f, (outSmooth + 60.0f) / 60.0f);
    padLevel += (lv > padLevel ? 0.4f : 0.08f) * (lv - padLevel);

    // Circuit background advances only while signal is present, and slowly.
    if (outSmooth > -60.0f)
    {
        animClock += 1.0f / 60.0f;
        for (auto& t : circuitTraces)
        {
            t.age += (1.0f / 60.0f) * 0.4f;
            if (t.age >= t.lifetime) regenTrace (t);
        }
    }
    repaint();
}

// ---------------- curve + spectrum ----------------

void UrielAudioProcessorEditor::pushSpectrum()
{
    const size_t got = proc.readPostSamples (scopeBuf, 2048);
    for (int i = 0; i < 2048; ++i)
        fftScratch[(size_t) i] = ((size_t) i < got ? scopeBuf[(size_t) i] : 0.0f) * fftWindow[(size_t) i];
    std::fill (fftScratch.begin() + 2048, fftScratch.end(), 0.0f);
    fft.performFrequencyOnlyForwardTransform (fftScratch.data());

    const double sr = proc.sampleRate();
    const float norm = 2.0f / 2048.0f;
    for (size_t i = 0; i < displayFreqs.size(); ++i)
    {
        const double bin = displayFreqs[i] * 2048.0 / sr;
        const int b0 = juce::jlimit (0, 1023, (int) bin);
        const float mag = fftScratch[(size_t) b0] * norm;
        const float db = juce::jlimit (-120.0f, 6.0f, juce::Decibels::gainToDecibels (mag, -120.0f));
        float& s = specDb[i];
        s += (db > s ? 0.5f : 0.08f) * (db - s);          // fast attack, slow release
    }
}

void UrielAudioProcessorEditor::rebuildCurveIfNeeded()
{
    const double sr = proc.sampleRate();
    const bool srChanged = (sr != curveSampleRate);
    curveSampleRate = sr;

    bool anyChanged = srChanged;
    for (int i = 0; i < UrielAudioProcessor::kMaxBands; ++i)
    {
        const auto b = proc.getBand (i);
        // Live gain includes the dynamic/spectral offset, so a breathing band's
        // hash changes every frame and its curve is recomputed at the position it
        // is actually processing — the dip/bump grows and shrinks in real time.
        const double dispGain = bandDisplayGainDb (i);
        juce::uint64 h = 1469598103934665603ULL;
        if (b.active && b.enabled)                        // disabled bands drop out of the curve
        {
            h = mixHash (h, b.freq); h = mixHash (h, dispGain); h = mixHash (h, b.q);
            h = mixHash (h, (double) b.type); h = mixHash (h, (double) b.slope);
        }
        else h = 0;

        if (h != bandHashes[(size_t) i] || srChanged)
        {
            bandHashes[(size_t) i] = h;
            if (b.active && b.enabled)
                urielBandResponseDb (b.type, b.freq, dispGain, b.q, b.slope, sr, displayFreqs, perBandDb[(size_t) i]);
            else
                std::fill (perBandDb[(size_t) i].begin(), perBandDb[(size_t) i].end(), 0.0f);
            anyChanged = true;
        }
    }

    if (anyChanged)
        for (size_t f = 0; f < combinedDb.size(); ++f)
        {
            float sum = 0.0f;
            for (int i = 0; i < UrielAudioProcessor::kMaxBands; ++i) sum += perBandDb[(size_t) i][f];
            combinedDb[f] = sum;
        }
}

double UrielAudioProcessorEditor::nearestSpectrumPeakFreq (double aroundFreq) const
{
    // Strongest spectrum local-max within ~0.4 octave of the click; else the click.
    const double lo = aroundFreq / 1.32, hi = aroundFreq * 1.32;
    double bestFreq = aroundFreq; float bestDb = -1000.0f;
    for (size_t i = 1; i + 1 < displayFreqs.size(); ++i)
    {
        const double f = displayFreqs[i];
        if (f < lo || f > hi) continue;
        if (specDb[i] > specDb[i - 1] && specDb[i] >= specDb[i + 1] && specDb[i] > bestDb)
        { bestDb = specDb[i]; bestFreq = f; }
    }
    return bestFreq;
}

void UrielAudioProcessorEditor::generateMatchBands()
{
    // Auto-EQ / match: clear existing bands, then place corrective bells that
    // flatten the current average spectrum toward a gentle pink (-3 dB/oct) target.
    for (int i = 0; i < UrielAudioProcessor::kMaxBands; ++i) proc.removeBand (i);

    static const double freqs[7] = { 90.0, 220.0, 500.0, 1200.0, 3000.0, 6500.0, 11000.0 };
    const auto sampleDb = [this] (double f)
    {
        size_t bi = 0; double bd = 1.0e12;
        for (size_t i = 0; i < displayFreqs.size(); ++i)
        { const double d = std::abs (displayFreqs[i] - f); if (d < bd) { bd = d; bi = i; } }
        return (double) specDb[bi];
    };
    const auto target = [] (double f, double ref) { return ref - 3.0 * std::log2 (f / 1000.0); };

    double ref = 0.0;
    for (double f : freqs) ref += sampleDb (f) + 3.0 * std::log2 (f / 1000.0);
    ref /= 7.0;

    for (double f : freqs)
    {
        const double dev = sampleDb (f) - target (f, ref);        // + = too loud here
        const double gain = juce::jlimit (-6.0, 6.0, -dev * 0.7);
        if (std::abs (gain) < 0.3) continue;
        proc.addBand ({ true, (float) f, (float) gain, 1.0f, (int) UrielFilterType::bell, 0, 0 });
    }
    proc.setSelectedBand (-1);
}

void UrielAudioProcessorEditor::showPresetMenu()
{
    juce::PopupMenu menu;
    const auto names = UrielAudioProcessor::getFactoryPresetNames();
    for (int i = 0; i < names.size(); ++i) menu.addItem (i + 1, names[i], true, i == currentPreset);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this), [this] (int r)
    {
        if (r <= 0) return;
        currentPreset = r - 1;
        proc.loadFactoryPreset (currentPreset);
        repaint();
    });
}

void UrielAudioProcessorEditor::drawPresetBar (juce::Graphics& g, const Layout& l, bool tron)
{
    const auto names = UrielAudioProcessor::getFactoryPresetNames();
    const auto nm = names[juce::jlimit (0, names.size() - 1, currentPreset)].toUpperCase();
    const float h = l.presetName.getHeight();

    g.setColour ((tron ? labelColour : juce::Colour (classicLabel)).withAlpha (0.75f));
    g.setFont (hudFont (juce::jmax (7.0f, h * 0.52f), false, 0.0f));
    g.drawText (juce::String::fromUTF8 ("\xe2\x97\x80"), l.presetPrev, juce::Justification::centred);
    g.drawText (juce::String::fromUTF8 ("\xe2\x96\xb6"), l.presetNext, juce::Justification::centred);
    g.setColour ((tron ? ktRed : juce::Colour (classicText)).withAlpha (0.85f));
    g.setFont (hudFont (juce::jmax (7.0f, h * 0.5f), false, 0.12f));
    g.drawText (nm, l.presetName, juce::Justification::centred);
}

float UrielAudioProcessorEditor::freqToX (double f, juce::Rectangle<float> r) const
{
    const double t = std::log (juce::jlimit (kFreqLo, kFreqHi, f) / kFreqLo) / std::log (kFreqHi / kFreqLo);
    return r.getX() + (float) t * r.getWidth();
}
double UrielAudioProcessorEditor::xToFreq (float x, juce::Rectangle<float> r) const
{
    const double t = juce::jlimit (0.0f, 1.0f, (x - r.getX()) / r.getWidth());
    return kFreqLo * std::pow (kFreqHi / kFreqLo, t);
}
float UrielAudioProcessorEditor::gainToY (double db, juce::Rectangle<float> r) const
{
    return r.getCentreY() - (float) (db / kGainRangeDb) * (r.getHeight() * 0.5f);
}
double UrielAudioProcessorEditor::yToGain (float y, juce::Rectangle<float> r) const
{
    return (double) ((r.getCentreY() - y) / (r.getHeight() * 0.5f)) * kGainRangeDb;
}

double UrielAudioProcessorEditor::bandDisplayGainDb (int i) const
{
    const auto b = proc.getBand (i);
    double g = b.gainDb;
    if (b.enabled && (b.dynamic || b.spectral)) g += proc.bandDynOffsetDb (i);
    return g;
}

int UrielAudioProcessorEditor::nodeAt (juce::Point<float> pt, const Layout& l) const
{
    const float rad = juce::jmax (10.0f, l.curve.getHeight() * 0.04f);
    int best = -1; float bestD = rad;
    for (int i = 0; i < UrielAudioProcessor::kMaxBands; ++i)
    {
        const auto b = proc.getBand (i);
        if (! b.active) continue;
        const juce::Point<float> c (freqToX (b.freq, l.curve),
                                    gainToY (juce::jlimit (-kGainRangeDb, kGainRangeDb, (float) bandDisplayGainDb (i)), l.curve));
        const float d = c.getDistanceFrom (pt);
        if (d < bestD) { bestD = d; best = i; }
    }
    return best;
}

// ---------------- knob model ----------------

juce::RangedAudioParameter* UrielAudioProcessorEditor::paramForKnob (int role) const
{
    switch (role)
    {
        case kDrive:     return proc.apvts.getParameter ("drive");
        case kClarity:   return proc.apvts.getParameter ("clarity");
        case kResonance: return proc.apvts.getParameter ("resonance");
        case kMix:       return proc.apvts.getParameter ("mix");
        case kOutput:    return proc.apvts.getParameter ("output");
        case kUnmask:    return proc.apvts.getParameter ("unmask");
        case kResSharp:  return proc.apvts.getParameter ("resSharpness");
        default:         return nullptr;                 // band / dynamic knobs
    }
}

UrielAudioProcessorEditor::KnobInfo UrielAudioProcessorEditor::knobInfo (int role) const
{
    const bool red = role <= kMix;
    KnobInfo k; k.accent = red ? ktRed : ktBlue; k.enabled = true;

    if (auto* param = paramForKnob (role))
    {
        k.v01 = param->getValue();
        const char* id = role == kDrive ? "drive" : role == kClarity ? "clarity"
                       : role == kResonance ? "resonance" : role == kMix ? "mix"
                       : role == kUnmask ? "unmask" : role == kResSharp ? "resSharpness" : "output";
        const float raw = proc.apvts.getRawParameterValue (id)->load();
        switch (role)
        {
            case kDrive:     k.label = "DRIVE";  k.value = juce::String (juce::roundToInt (raw)) + "%"; break;
            case kClarity:   k.label = "CLARITY";k.value = juce::String (juce::roundToInt (raw)) + "%"; break;
            case kResonance: k.label = "RESON";  k.value = juce::String (juce::roundToInt (raw)) + "%"; break;
            case kMix:       k.label = "MIX";    k.value = juce::String (juce::roundToInt (raw)) + "%"; break;
            case kUnmask:    k.label = "UNMASK"; k.value = juce::String (juce::roundToInt (raw)) + "%"; k.accent = ktRed; break;
            case kResSharp:  k.label = "SHARP";  k.value = juce::String (juce::roundToInt (raw)) + "%"; k.accent = amber; break;
            case kOutput:    k.label = "OUTPUT"; k.value = (raw >= 0 ? "+" : "") + juce::String (raw, 1); break;
            default: break;
        }
        return k;
    }

    // Band + dynamic knobs act on the selected node.
    const int sel = proc.getSelectedBand();
    const bool has = sel >= 0 && proc.getBand (sel).active;
    const auto b = has ? proc.getBand (sel) : UrielAudioProcessor::Band {};
    const bool dyn = has && (b.dynamic || b.spectral);   // spectral shares the dyn controls
    k.enabled = has;
    switch (role)
    {
        case kBandFreq:
            k.label = "FREQ";
            k.v01 = (float) (std::log (juce::jlimit (kFreqLo, kFreqHi, (double) b.freq) / kFreqLo) / std::log (kFreqHi / kFreqLo));
            k.value = has ? freqLabel (b.freq) : "--";
            break;
        case kBandGain:
            k.label = "GAIN";
            k.v01 = juce::jlimit (0.0f, 1.0f, (b.gainDb + kGainRangeDb) / (2.0f * kGainRangeDb));
            k.value = has ? ((b.gainDb >= 0 ? "+" : "") + juce::String (b.gainDb, 1)) : "--";
            break;
        case kBandQ:
            k.label = "Q";
            k.v01 = (float) (std::log (juce::jlimit (0.1, 10.0, (double) b.q) / 0.1) / std::log (10.0 / 0.1));
            k.value = has ? juce::String (b.q, 2) : "--";
            break;
        case kDynThresh:
            k.enabled = dyn; k.label = "THRESH";
            k.v01 = juce::jlimit (0.0f, 1.0f, (b.threshold + 90.0f) / 90.0f);
            k.value = dyn ? juce::String (juce::roundToInt (b.threshold)) : "--";
            break;
        case kDynRange:
            k.enabled = dyn; k.label = "RANGE"; k.accent = (b.range < 0.0f ? ktRed : ktBlue);
            k.v01 = juce::jlimit (0.0f, 1.0f, (b.range + 30.0f) / 60.0f);
            k.value = dyn ? ((b.range >= 0 ? "+" : "") + juce::String (b.range, 1)) : "--";
            break;
        case kDynAttack:
            k.enabled = dyn; k.label = "ATT";
            k.v01 = (float) (std::log (juce::jlimit (0.1, 500.0, (double) b.attackMs) / 0.1) / std::log (500.0 / 0.1));
            k.value = dyn ? (b.attackMs < 10.0f ? juce::String (b.attackMs, 1) : juce::String (juce::roundToInt (b.attackMs))) : "--";
            break;
        case kDynRelease:
        default:
            k.enabled = dyn; k.label = "REL";
            k.v01 = (float) (std::log (juce::jlimit (1.0, 2000.0, (double) b.releaseMs) / 1.0) / std::log (2000.0 / 1.0));
            k.value = dyn ? juce::String (juce::roundToInt (b.releaseMs)) : "--";
            break;
    }
    return k;
}

void UrielAudioProcessorEditor::applyKnob01 (int role, float new01)
{
    new01 = juce::jlimit (0.0f, 1.0f, new01);
    if (auto* param = paramForKnob (role))
    {
        param->setValueNotifyingHost (new01);
        return;
    }
    const int sel = proc.getSelectedBand();
    if (sel < 0) return;
    auto b = proc.getBand (sel);
    switch (role)
    {
        case kBandFreq:   b.freq      = (float) (kFreqLo * std::pow (kFreqHi / kFreqLo, (double) new01)); break;
        case kBandGain:   b.gainDb    = -kGainRangeDb + new01 * 2.0f * kGainRangeDb; break;
        case kBandQ:      b.q         = (float) (0.1 * std::pow (10.0 / 0.1, (double) new01)); break;
        case kDynThresh:  b.threshold = -90.0f + new01 * 90.0f; break;
        case kDynRange:   b.range     = -30.0f + new01 * 60.0f; break;
        case kDynAttack:  b.attackMs  = (float) (0.1 * std::pow (500.0 / 0.1, (double) new01)); break;
        case kDynRelease: b.releaseMs = (float) (1.0 * std::pow (2000.0 / 1.0, (double) new01)); break;
        default: break;
    }
    proc.setBand (sel, b);
}

// ---------------- layout ----------------

UrielAudioProcessorEditor::Layout UrielAudioProcessorEditor::computeLayout() const
{
    const auto B = getLocalBounds().toFloat();
    const float W = B.getWidth(), H = B.getHeight();
    Layout l;

    l.footer = { W * 0.045f, H * 0.92f, W * 0.91f, H * 0.055f };

    // Knob columns down each side.
    const float kw = W * 0.11f, kh = H * 0.185f;
    const float colTop = H * 0.145f;
    for (int i = 0; i < 4; ++i)
    {
        l.knob[i]     = { W * 0.02f,          colTop + (float) i * kh, kw, kh };   // left / red
        l.knob[4 + i] = { W * 0.87f,          colTop + (float) i * kh, kw, kh };   // right / blue
    }

    // Central EQ panel between the columns.
    l.curve = { W * 0.155f, H * 0.16f, W * 0.69f, H * 0.60f };

    // Seven-seg readout under the panel.
    l.sevenSeg = { W * 0.40f, H * 0.785f, W * 0.20f, H * 0.085f };

    // Dynamic-EQ mini-knobs share the seven-seg band; drawn only when the
    // selected band is dynamic (progressive disclosure).
    {
        const float dw = W * 0.086f, dh = H * 0.125f, gap = W * 0.012f;
        const float total = dw * 4.0f + gap * 3.0f;
        float x = W * 0.5f - total * 0.5f;
        for (int i = 0; i < 4; ++i) { l.knob[kDynThresh + i] = { x, H * 0.755f, dw, dh }; x += dw + gap; }
    }

    // Unmask knob lives in the top strip, between the wordmark and the input
    // triangles; drawn only when a sidechain is connected.
    l.unmaskKnob = { W * 0.44f, H * 0.028f, W * 0.09f, H * 0.11f };

    // Resonance Sharpness shares the bottom strip; drawn when Resonance > 0 and
    // no dynamic band is selected (which takes priority over this space).
    l.resSharpKnob = { W * 0.5f - W * 0.045f, H * 0.755f, W * 0.09f, H * 0.13f };

    // Preset bar (under the wordmark): prev arrow, name (click for menu), next.
    l.presetPrev = { W * 0.14f,  H * 0.112f, W * 0.022f, H * 0.038f };
    l.presetName = { W * 0.164f, H * 0.112f, W * 0.236f, H * 0.038f };
    l.presetNext = { W * 0.402f, H * 0.112f, W * 0.022f, H * 0.038f };

    // Footer chips.
    const float chipH = H * 0.05f, chipY = H * 0.895f;
    l.bypassChip   = { W * 0.112f, chipY, W * 0.072f, chipH };
    l.abChip       = { W * 0.190f, chipY, W * 0.050f, chipH };  // ADD
    l.dynChip      = { W * 0.246f, chipY, W * 0.050f, chipH };  // DYN
    l.flatChip     = { W * 0.302f, chipY, W * 0.050f, chipH };  // FLAT
    l.gainChip     = { W * 0.358f, chipY, W * 0.072f, chipH };  // A.GAIN
    l.matchChip    = { W * 0.436f, chipY, W * 0.064f, chipH };  // MATCH
    l.spectralChip = { W * 0.506f, chipY, W * 0.090f, chipH };  // SPECTRAL
    l.modeChip     = { W * 0.735f, chipY, W * 0.11f,  chipH };
    return l;
}

// ---------------- paint entry ----------------

void UrielAudioProcessorEditor::paint (juce::Graphics& g)
{
    const auto l = computeLayout();
    if (mode() == UiMode::tron) paintTron (g, l);
    else                        paintClassic (g, l);
    drawNodeHud (g, l);
}

// ---------------- Tron background + circuit ----------------

void UrielAudioProcessorEditor::drawTronBackground (juce::Graphics& g, juce::Rectangle<float> b)
{
    g.setGradientFill (juce::ColourGradient (tronBg, b.getCentreX(), b.getY(),
                                             tronBgEdge, b.getCentreX(), b.getBottom(), false));
    g.fillAll();
    g.setColour (ktTeal.withAlpha (0.05f));
    const float grid = juce::jmax (18.0f, b.getHeight() * 0.055f);
    for (float x = grid; x < b.getWidth(); x += grid)  g.fillRect (juce::Rectangle<float> (x, 0.0f, 0.5f, b.getHeight()));
    for (float y = grid; y < b.getHeight(); y += grid) g.fillRect (juce::Rectangle<float> (0.0f, y, b.getWidth(), 0.5f));
}

void UrielAudioProcessorEditor::regenTrace (CircuitTrace& t) const
{
    static juce::Random rng;
    const float W = (float) getWidth(), H = (float) getHeight();
    const float grid = juce::jmax (24.0f, H * 0.07f);
    const auto snap = [grid] (float v) { return std::round (v / grid) * grid; };
    t.pts.clear();
    juce::Point<float> p (snap (rng.nextFloat() * W), snap (rng.nextFloat() * H));
    t.pts.push_back (p);
    int dir = rng.nextInt (4);
    const int steps = 4 + rng.nextInt (6);
    const juce::Point<float> dv[4] = { { 1, 0 }, { 0, 1 }, { -1, 0 }, { 0, -1 } };
    for (int i = 0; i < steps; ++i)
    {
        dir = (dir + (rng.nextBool() ? 1 : 3)) % 4;
        p += dv[dir] * (grid * (float) (1 + rng.nextInt (4)));
        p.x = juce::jlimit (0.0f, W, p.x);
        p.y = juce::jlimit (0.0f, H, p.y);
        t.pts.push_back (p);
    }
    t.totalLen = 0.0f;
    for (size_t i = 1; i < t.pts.size(); ++i) t.totalLen += t.pts[i].getDistanceFrom (t.pts[i - 1]);
    t.age = 0.0f;
    t.lifetime = 2.2f + rng.nextFloat() * 2.8f;
}

void UrielAudioProcessorEditor::drawCircuitTraces (juce::Graphics& g)
{
    for (auto& t : circuitTraces)
    {
        if (t.pts.size() < 2 || t.totalLen <= 0.0f) continue;
        const float lf = t.lifetime > 0.0f ? t.age / t.lifetime : 1.0f;
        float head = 1.0f, alpha = 0.8f;
        if (lf < 0.4f)        head = lf / 0.4f;
        else if (lf >= 0.72f) alpha = 0.8f * juce::jmax (0.0f, 1.0f - (lf - 0.72f) / 0.28f);

        const float target = head * t.totalLen;
        juce::Path p; p.startNewSubPath (t.pts[0]);
        float acc = 0.0f; juce::Point<float> hd = t.pts[0];
        for (size_t i = 1; i < t.pts.size(); ++i)
        {
            const auto seg = t.pts[i] - t.pts[i - 1];
            const float sl = seg.getDistanceFromOrigin();
            if (acc + sl <= target) { p.lineTo (t.pts[i]); acc += sl; hd = t.pts[i]; }
            else { hd = t.pts[i - 1] + seg * ((target - acc) / juce::jmax (1.0e-4f, sl)); p.lineTo (hd); break; }
        }
        g.setColour (ktBlue.withAlpha (0.09f * alpha));
        g.strokePath (p, juce::PathStrokeType (3.5f));
        g.setColour (ktBlue.withAlpha (0.5f * alpha));
        g.strokePath (p, juce::PathStrokeType (1.0f));
        if (head < 1.0f)
        {
            g.setColour (ktBlueBright.withAlpha (0.22f * alpha));
            g.fillEllipse (hd.x - 5.0f, hd.y - 5.0f, 10.0f, 10.0f);
            g.setColour (juce::Colours::white.withAlpha (0.85f * alpha));
            g.fillEllipse (hd.x - 1.8f, hd.y - 1.8f, 3.6f, 3.6f);
        }
    }
}

void UrielAudioProcessorEditor::drawCornerFrame (juce::Graphics& g, juce::Rectangle<float> b) const
{
    const float m = juce::jmin (b.getWidth(), b.getHeight()) * 0.04f;
    const float len = b.getWidth() * 0.14f;
    const auto corner = [&] (juce::Point<float> p, float dx, float dy, juce::Colour c)
    {
        g.setColour (c.withAlpha (0.85f));
        g.drawLine (p.x, p.y, p.x + dx * len, p.y, 2.0f);
        g.drawLine (p.x, p.y, p.x, p.y + dy * len * 0.6f, 2.0f);
        juce::Path tri;
        tri.addTriangle (p.x, p.y, p.x + dx * m * 0.9f, p.y, p.x, p.y + dy * m * 0.9f);
        g.setColour (c); g.fillPath (tri);
    };
    corner ({ b.getX() + m,     b.getY() + m },     1,  1, ktRed);
    corner ({ b.getRight() - m, b.getY() + m },    -1,  1, ktBlue);
    corner ({ b.getX() + m,     b.getBottom() - m }, 1, -1, ktBlue);
    corner ({ b.getRight() - m, b.getBottom() - m },-1, -1, ktRed);
}

void UrielAudioProcessorEditor::drawLogo (juce::Graphics& g, juce::Rectangle<float> r) const
{
    // Hyper-futuristic "W" — a sharp, mitered chevron letterform with a neon
    // bloom and a top-lit bright core (WipEout / Tron livery). The Wolf mark.
    const float x = r.getX(), y = r.getY(), w = r.getWidth(), h = r.getHeight();

    juce::Path wp;
    wp.startNewSubPath (x,             y);              // top-left tip
    wp.lineTo          (x + w * 0.28f, y + h);          // outer valley 1
    wp.lineTo          (x + w * 0.50f, y + h * 0.40f);  // centre peak
    wp.lineTo          (x + w * 0.72f, y + h);          // outer valley 2
    wp.lineTo          (x + w,         y);              // top-right tip

    const auto sharp = [] (float width)
    {
        return juce::PathStrokeType (juce::jmax (1.2f, width),
                                     juce::PathStrokeType::mitered,
                                     juce::PathStrokeType::butt);
    };

    g.setColour (ktRed.withAlpha (0.07f));
    g.strokePath (wp, sharp (h * 0.44f));
    g.setColour (ktRed.withAlpha (0.16f));
    g.strokePath (wp, sharp (h * 0.26f));

    g.setGradientFill (juce::ColourGradient (ktRed.brighter (0.95f), x, y,
                                             ktRed.withMultipliedBrightness (0.6f), x, y + h,
                                             false));
    g.strokePath (wp, sharp (h * 0.13f));

    const float nx = x + w * 0.50f, ny = y + h * 0.40f, nr = h * 0.055f;
    g.setColour (ktBlueBright.withAlpha (0.95f));
    g.fillEllipse (nx - nr, ny - nr, nr * 2.0f, nr * 2.0f);
}

void UrielAudioProcessorEditor::drawConnector (juce::Graphics& g, juce::Point<float> a,
                                               juce::Point<float> b, juce::Colour c) const
{
    g.setColour (c.withAlpha (0.35f));
    g.drawLine (a.x, a.y, b.x, b.y, 1.6f);
    g.setColour (c.withAlpha (0.9f));
    g.fillEllipse (a.x - 2.2f, a.y - 2.2f, 4.4f, 4.4f);
    g.fillEllipse (b.x - 2.2f, b.y - 2.2f, 4.4f, 4.4f);
    if (outSmooth > -60.0f)
    {
        const float ph = std::fmod (animClock * 0.35f + (a.x + a.y) * 0.0016f, 1.0f);
        const auto e = a + (b - a) * ph;
        g.setColour (c.withAlpha (0.22f));
        g.fillEllipse (e.x - 5.0f, e.y - 5.0f, 10.0f, 10.0f);
        g.setColour (ktBlueBright.withAlpha (0.9f));
        g.fillEllipse (e.x - 2.0f, e.y - 2.0f, 4.0f, 4.0f);
    }
}

// ---------------- knobs / chips / triangles / seven-seg ----------------

// WOLF PEARL RAZOR, same as every other page — see Source/UI/WolfKnob.h.
//
// This used to be its own painter, and that is exactly why the last "improve
// all the knobs" pass appeared to do nothing: it rewrote a different one of the
// five. The body, ring, pointer and readout are the shared knob now; the only
// thing left here is the label, which is Uriel's own layout.
void UrielAudioProcessorEditor::drawKnob (juce::Graphics& g, juce::Rectangle<float> r,
                                          const KnobInfo& k, bool ticks, bool tron, bool hero) const
{
    const auto  accent = tron ? k.accent : juce::Colour (classicLabel);
    const float a   = k.enabled ? 1.0f : 0.32f;
    const auto  c   = juce::Point<float> (r.getCentreX(), r.getCentreY() - r.getHeight() * 0.06f);
    const float rad = juce::jmin (r.getWidth(), r.getHeight()) * 0.34f;

    WolfKnob::Style st;
    st.accent = accent;
    st.dim    = a;
    st.ticks  = ticks;
    st.hero   = hero;
    // Uriel shows its value permanently rather than only on hover, so the
    // readout window is the centre text and the hover state only lights the
    // halo — no bubble, or it would replace the number with itself.
    st.centreText = k.value;
    st.hover      = r.contains (getMouseXYRelative().toFloat()) ? 1.0f : 0.0f;

    // Sized so the shared knob's outermost mark lands where this page's old
    // tick ring did (1.24 * rad), which keeps every surrounding layout intact.
    WolfKnob::draw (g, juce::Rectangle<float> (rad * 2.32f, rad * 2.32f).withCentre (c),
                    k.v01, st);

    // Label below.
    g.setColour (accent.withAlpha (0.9f * a));
    g.setFont (hudFont (juce::jmax (7.0f, rad * 0.32f), false, 0.10f));
    g.drawText (k.label, juce::Rectangle<float> (r.getX(), c.y + rad * 1.24f, r.getWidth(), rad * 0.7f),
                juce::Justification::centred);
}

void UrielAudioProcessorEditor::drawChip (juce::Graphics& g, juce::Rectangle<float> r,
                                          const juce::String& label, juce::Colour accent, bool lit) const
{
    const float sl = r.getHeight() * 0.5f;
    juce::Path p;
    p.startNewSubPath (r.getX() + sl, r.getY());
    p.lineTo (r.getRight(), r.getY());
    p.lineTo (r.getRight() - sl, r.getBottom());
    p.lineTo (r.getX(), r.getBottom());
    p.closeSubPath();
    if (lit) { g.setColour (accent.withAlpha (0.16f)); g.fillPath (p); }
    g.setColour (accent.withAlpha (lit ? 0.3f : 0.14f));
    g.strokePath (p, juce::PathStrokeType (3.0f));
    g.setColour (accent.withAlpha (lit ? 1.0f : 0.5f));
    g.strokePath (p, juce::PathStrokeType (1.2f));
    g.setColour (accent.withAlpha (lit ? 1.0f : 0.6f));
    g.setFont (hudFont (juce::jmax (7.0f, r.getHeight() * 0.42f), false, 0.06f));
    g.drawText (label, r, juce::Justification::centred);
}

void UrielAudioProcessorEditor::drawTriRow (juce::Graphics& g, juce::Rectangle<float> r,
                                            juce::Colour c, bool pointRight, float level) const
{
    const int n = 3;
    const float gap = r.getHeight() * 0.12f;
    const float th = (r.getHeight() - gap * (n - 1)) / (float) n;
    for (int i = 0; i < n; ++i)
    {
        const float y = r.getY() + (float) i * (th + gap);
        const bool on = level > (float) (n - 1 - i) / (float) n;
        juce::Path t;
        if (pointRight) t.addTriangle (r.getX(), y, r.getRight(), y + th * 0.5f, r.getX(), y + th);
        else            t.addTriangle (r.getRight(), y, r.getX(), y + th * 0.5f, r.getRight(), y + th);
        if (on) { g.setColour (c); g.fillPath (t); }
        g.setColour (c.withAlpha (on ? 1.0f : 0.35f));
        g.strokePath (t, juce::PathStrokeType (1.2f));
    }
}

void UrielAudioProcessorEditor::drawSevenSeg (juce::Graphics& g, juce::Rectangle<float> area,
                                              const juce::String& digits, juce::Colour col) const
{
    static const unsigned char map[10] = { 0x3F,0x06,0x5B,0x4F,0x66,0x6D,0x7D,0x07,0x7F,0x6F };
    const int n = juce::jmax (1, digits.length());
    const float gap = area.getWidth() * 0.04f;
    const float dw = (area.getWidth() - gap * (float) (n - 1)) / (float) n;
    const float dh = area.getHeight();
    const float t = juce::jmin (dw, dh) * 0.16f;
    for (int i = 0; i < n; ++i)
    {
        const float x = area.getX() + (float) i * (dw + gap);
        const auto ch = digits[i];
        const unsigned char segs = (ch >= '0' && ch <= '9') ? map[ch - '0'] : 0;
        const float x0 = x + t, x1 = x + dw - t, ym = area.getY() + dh * 0.5f;
        const float y0 = area.getY() + t, y1 = area.getY() + dh - t;
        const auto seg = [&] (int bit, float ax, float ay, float bx, float by)
        {
            g.setColour ((segs & (1 << bit)) ? col : col.withAlpha (0.10f));
            g.drawLine (ax, ay, bx, by, t);
        };
        seg (0, x0, y0, x1, y0); seg (1, x1, y0, x1, ym); seg (2, x1, ym, x1, y1);
        seg (3, x0, y1, x1, y1); seg (4, x0, ym, x0, y1); seg (5, x0, y0, x0, ym);
        seg (6, x0, ym, x1, ym);
    }
}

// ---------------- the EQ curve panel ----------------

void UrielAudioProcessorEditor::drawCurvePanel (juce::Graphics& g, const Layout& l, bool tron)
{
    const auto r = l.curve;
    const auto grid = tron ? ktTeal : juce::Colour (classicLine);
    const auto curveHi = tron ? ktBlueBright : juce::Colour (0xff8fb7ff);

    // Panel backing.
    g.setColour ((tron ? tronBg : classicBg).withAlpha (tron ? 0.55f : 1.0f));
    g.fillRoundedRectangle (r, 6.0f);

    juce::Graphics::ScopedSaveState clip (g);
    { juce::Path cp; cp.addRoundedRectangle (r, 6.0f); g.reduceClipRegion (cp); }

    // dB grid lines (0, +/-6, +/-12, +/-18).
    for (int db = -18; db <= 18; db += 6)
    {
        const float y = gainToY (db, r);
        g.setColour (grid.withAlpha (db == 0 ? 0.45f : 0.16f));
        g.drawLine (r.getX(), y, r.getRight(), y, db == 0 ? 1.2f : 0.7f);
        if (db != 0)
        {
            g.setColour (grid.withAlpha (0.5f));
            g.setFont (hudFont (juce::jmax (7.0f, r.getHeight() * 0.045f), false, 0.0f));
            g.drawText ((db > 0 ? "+" : "") + juce::String (db), r.getX() + 3.0f, y - 8.0f, 26.0f, 16.0f,
                        juce::Justification::left);
        }
    }
    // Decade freq lines + labels.
    for (double f : { 30.0, 50.0, 100.0, 200.0, 300.0, 500.0, 1000.0, 2000.0, 3000.0, 5000.0, 10000.0 })
    {
        const float x = freqToX (f, r);
        const bool major = (f == 100.0 || f == 1000.0 || f == 10000.0);
        g.setColour (grid.withAlpha (major ? 0.28f : 0.12f));
        g.drawLine (x, r.getY(), x, r.getBottom(), major ? 0.9f : 0.6f);
        if (major)
        {
            g.setColour (grid.withAlpha (0.55f));
            g.setFont (hudFont (juce::jmax (7.0f, r.getHeight() * 0.045f), false, 0.05f));
            g.drawText (freqLabel (f), x - 18.0f, r.getBottom() - 15.0f, 36.0f, 13.0f, juce::Justification::centred);
        }
    }

    // Live spectrum (faint fill from the bottom).
    {
        juce::Path spec; spec.startNewSubPath (r.getX(), r.getBottom());
        for (size_t i = 0; i < displayFreqs.size(); ++i)
        {
            const float x = freqToX (displayFreqs[i], r);
            const float t = juce::jlimit (0.0f, 1.0f, (specDb[i] + 84.0f) / 84.0f);   // -84..0 dB -> panel
            const float y = r.getBottom() - t * r.getHeight();
            spec.lineTo (x, y);
        }
        spec.lineTo (r.getRight(), r.getBottom()); spec.closeSubPath();
        g.setColour ((tron ? ktBlue : juce::Colour (0xff6f8fbf)).withAlpha (0.12f));
        g.fillPath (spec);
    }

    // The EQ response curve, with a coloured fill split at 0 dB (cyan boost / red cut).
    juce::Path curve;
    for (size_t i = 0; i < displayFreqs.size(); ++i)
    {
        const float x = freqToX (displayFreqs[i], r);
        const float y = gainToY (juce::jlimit (-kGainRangeDb - 6.0f, kGainRangeDb + 6.0f, combinedDb[i]), r);
        if (i == 0) curve.startNewSubPath (x, y); else curve.lineTo (x, y);
    }
    {
        juce::Path fill = curve;
        fill.lineTo (r.getRight(), gainToY (0.0, r));
        fill.lineTo (r.getX(), gainToY (0.0, r));
        fill.closeSubPath();
        juce::ColourGradient grad (ktRed.withAlpha (0.16f), 0.0f, r.getBottom(),
                                   (tron ? ktBlue : curveHi).withAlpha (0.16f), 0.0f, r.getY(), false);
        grad.addColour (0.5, (tron ? ktBlue : curveHi).withAlpha (0.02f));
        g.setGradientFill (grad);
        g.fillPath (fill);
    }
    g.setColour ((tron ? ktBlue : curveHi).withAlpha (0.35f));
    g.strokePath (curve, juce::PathStrokeType (4.0f, juce::PathStrokeType::curved));
    g.setColour (curveHi);
    g.strokePath (curve, juce::PathStrokeType (1.6f, juce::PathStrokeType::curved));

    // Unmask ducking overlay: a live red carve from the 0 dB line down to the
    // per-band reduction the sidechain is currently pushing, showing exactly
    // where this track is being pulled down to make room.
    {
        const int nb = proc.unmaskNumBands();
        const float zeroY = gainToY (0.0, r);
        juce::Path duck;
        bool any = false, started = false;
        float lastX = zeroY;
        for (int k = 0; k < nb; ++k)
        {
            const float rdb = (float) proc.unmaskBandReductionDb (k);        // <= 0
            if (rdb < -0.2f) any = true;
            const float x = freqToX (proc.unmaskBandFreq (k), r);
            const float y = gainToY (juce::jlimit (-kGainRangeDb, 0.0f, rdb), r);
            if (! started) { duck.startNewSubPath (x, zeroY); duck.lineTo (x, y); started = true; }
            else duck.lineTo (x, y);
            lastX = x;
        }
        if (any && started)
        {
            duck.lineTo (lastX, zeroY);
            duck.closeSubPath();
            g.setColour (ktRed.withAlpha (0.20f));
            g.fillPath (duck);
            g.setColour (ktRed.withAlpha (0.7f));
            g.strokePath (duck, juce::PathStrokeType (1.2f, juce::PathStrokeType::curved));
        }
    }

    // Auto-Resonance overlay: live amber marks wherever the dynamic resonance
    // engine is currently taming a resonant peak (never invisible processing).
    {
        const int nb = proc.resonanceNumBands();
        for (int k = 0; k < nb; ++k)
        {
            const float rdb = (float) proc.resonanceReductionDb (k);        // <= 0
            if (rdb > -0.3f) continue;
            const float x = freqToX (proc.resonanceBandFreq (k), r);
            const float y = gainToY (juce::jlimit (-kGainRangeDb, 0.0f, rdb), r);
            const float zeroY = gainToY (0.0, r);
            g.setColour (amber.withAlpha (0.5f));
            g.drawLine (x, zeroY, x, y, 2.0f);
            g.setColour (amber);
            g.fillEllipse (x - 3.0f, y - 3.0f, 6.0f, 6.0f);
        }
    }

    // Band nodes.
    const int sel = proc.getSelectedBand();
    int shown = 0;
    for (int i = 0; i < UrielAudioProcessor::kMaxBands; ++i)
    {
        const auto b = proc.getBand (i);
        if (! b.active) continue;
        ++shown;
        const bool isSel = (i == sel);
        const bool off = ! b.enabled;                     // disabled: greyed + hollow
        auto col = (b.gainDb < -0.05) ? ktRed : (tron ? ktBlue : curveHi);
        if (off) col = juce::Colour (0xff707a86);
        const float nr = isSel ? 7.5f : 5.5f;
        const bool isDyn = ! off && b.dynamic && std::abs (b.range) > 0.01f;
        const bool isSpec = ! off && b.spectral && std::abs (b.range) > 0.01f;
        const bool showDyn = isDyn || isSpec;
        const auto dynCol = isSpec ? specViolet : col;      // spectral = violet, dynamic = node colour

        // The node rides its LIVE gain (static + current dynamic/spectral offset)
        // so the numbered node itself shows what the band is doing in real time.
        // Gain-drag is delta-based (see mouseDrag), so the node still tracks the
        // cursor exactly while being dragged — no snap, whatever the offset.
        const juce::Point<float> cStatic (freqToX (b.freq, r),
                                          gainToY (juce::jlimit (-kGainRangeDb, kGainRangeDb, (float) b.gainDb), r));
        const juce::Point<float> c (cStatic.x,
                                    gainToY (juce::jlimit (-kGainRangeDb, kGainRangeDb, (float) bandDisplayGainDb (i)), r));

        // Dynamic/spectral range ghost: a dashed "track" from the resting (static)
        // position to the range extent, a hollow target at the extent, and a faint
        // ring at the resting position — the numbered node rides this track live.
        if (showDyn)
        {
            const float gy = gainToY (juce::jlimit (-kGainRangeDb, kGainRangeDb, (float) (b.gainDb + b.range)), r);
            g.setColour (dynCol.withAlpha (0.5f));
            for (float y = juce::jmin (cStatic.y, gy); y < juce::jmax (cStatic.y, gy); y += 6.0f)
                g.fillRect (cStatic.x - 0.7f, y, 1.4f, 3.0f);
            g.drawEllipse (cStatic.x - nr * 0.8f, gy - nr * 0.8f, nr * 1.6f, nr * 1.6f, 1.2f);
            g.setColour (dynCol.withAlpha (0.3f));
            g.drawEllipse (cStatic.x - nr * 0.5f, cStatic.y - nr * 0.5f, nr, nr, 1.0f);
        }

        if (! off)                                        // filled disk + glow when enabled
        {
            g.setColour (col.withAlpha (0.25f));
            g.fillEllipse (c.x - nr * 1.8f, c.y - nr * 1.8f, nr * 3.6f, nr * 3.6f);
            g.setColour (col);
            g.fillEllipse (c.x - nr, c.y - nr, nr * 2.0f, nr * 2.0f);
        }
        else                                              // hollow ring when disabled
        {
            g.setColour ((tron ? tronBg : classicBg).withAlpha (0.85f));
            g.fillEllipse (c.x - nr, c.y - nr, nr * 2.0f, nr * 2.0f);
            g.setColour (col.withAlpha (0.8f));
            g.drawEllipse (c.x - nr, c.y - nr, nr * 2.0f, nr * 2.0f, 1.5f);
        }
        if (isSel)
        {
            g.setColour (juce::Colours::white.withAlpha (off ? 0.5f : 0.9f));
            g.drawEllipse (c.x - nr - 3.0f, c.y - nr - 3.0f, (nr + 3.0f) * 2.0f, (nr + 3.0f) * 2.0f, 1.4f);
        }
        if (i == proc.getSoloBand())                     // solo/listen indicator
        {
            g.setColour (amber);
            g.drawEllipse (c.x - nr - 5.5f, c.y - nr - 5.5f, (nr + 5.5f) * 2.0f, (nr + 5.5f) * 2.0f, 1.8f);
        }
        g.setColour (off ? col.withAlpha (0.9f) : (tron ? tronBg : classicBg));
        g.setFont (hudFont (nr * 1.3f, true, 0.0f, true));
        g.drawText (juce::String (shown), juce::Rectangle<float> (c.x - nr, c.y - nr, nr * 2.0f, nr * 2.0f),
                    juce::Justification::centred);

        // Non-stereo routing badge (L / R / M / S) above the node.
        if (b.routing != 0)
        {
            static const char* rl[5] = { "", "L", "R", "M", "S" };
            g.setColour (amber);
            g.setFont (hudFont (juce::jmax (8.0f, nr * 1.15f), true, 0.0f));
            g.drawText (rl[juce::jlimit (0, 4, b.routing)],
                        juce::Rectangle<float> (c.x - nr * 1.6f, c.y - nr * 3.0f, nr * 3.2f, nr * 1.6f),
                        juce::Justification::centred);
        }
    }

    // Panel frame.
    g.setColour ((tron ? ktBlue : juce::Colour (classicLine)).withAlpha (tron ? 0.4f : 0.8f));
    g.drawRoundedRectangle (r, 6.0f, 1.2f);
}

// ---------------- TRON ----------------

void UrielAudioProcessorEditor::paintTron (juce::Graphics& g, const Layout& l)
{
    const auto B = getLocalBounds().toFloat();
    const float W = B.getWidth(), H = B.getHeight();
    drawTronBackground (g, B);
    drawCircuitTraces (g);

    // Boot-up materialize sweep.
    const float reveal = juce::jlimit (0.0f, 1.0f, (float) introTicks / 80.0f);
    const float scanY = reveal * H;
    juce::Graphics::ScopedSaveState fg (g);
    if (reveal < 1.0f)
        g.reduceClipRegion (juce::Rectangle<int> (0, 0, juce::roundToInt (W), juce::roundToInt (scanY)));

    drawCornerFrame (g, B);
    drawLogo (g, { W * 0.05f, H * 0.052f, W * 0.042f, H * 0.062f });
    g.setColour (ktRed.withAlpha (0.9f));
    g.setFont (hudFont (juce::jmax (8.0f, H * 0.030f), true, 0.22f));
    g.drawText ("WOLF URIEL EQ", juce::Rectangle<float> (W * 0.14f, H * 0.05f, W * 0.44f, H * 0.07f),
                juce::Justification::centredLeft);
    drawPresetBar (g, l, true);

    // Input/output triangles + I/O readouts, top centre-right.
    const float lvl = padLevel;
    drawTriRow (g, { W * 0.55f, H * 0.05f, W * 0.022f, H * 0.075f }, ktRed, true, lvl);
    drawTriRow (g, { W * 0.6f,  H * 0.05f, W * 0.022f, H * 0.075f }, ktBlue, false, juce::jlimit (0.0f, 1.0f, (inSmooth + 60.0f) / 60.0f));
    g.setColour (labelColour.withAlpha (0.8f));
    g.setFont (hudFont (juce::jmax (7.0f, H * 0.02f), false, 0.16f));
    const auto dbTxt = [] (float db) { return db <= -119.0f ? juce::String ("--") : juce::String (db, 1); };
    g.drawText ("IN " + dbTxt (inSmooth) + "   OUT " + dbTxt (outSmooth) + "   LUFS " + dbTxt (lufsSmooth),
                juce::Rectangle<float> (W * 0.63f, H * 0.05f, W * 0.32f, H * 0.075f), juce::Justification::centredRight);

    // Knob columns with patch-cable connectors.
    for (int i = 1; i < 4; ++i) drawConnector (g, l.knob[i - 1].getCentre(), l.knob[i].getCentre(), ktRed);
    for (int i = 1; i < 4; ++i) drawConnector (g, l.knob[4 + i - 1].getCentre(), l.knob[4 + i].getCentre(), ktBlue);
    const int sel = proc.getSelectedBand();
    const bool hasSel = sel >= 0 && proc.getBand (sel).active;
    const bool dynSel = hasSel && proc.getBand (sel).dynamic;
    const bool specSel = hasSel && proc.getBand (sel).spectral;
    const bool tickKnob[kNumKnobs] = { true, false, false, true, true, false, false, true, false, false, false, false };
    for (int i = 0; i < kNumKnobs; ++i)
    {
        if (i >= kDynThresh && ! (dynSel || specSel)) continue;  // progressive disclosure
        drawKnob (g, l.knob[i], knobInfo (i), tickKnob[i], true);
    }

    // Unmask knob — appears only when a sidechain is connected (progressive
    // disclosure), with a live green sidechain-present dot.
    if (proc.sidechainActive())
    {
        drawKnob (g, l.unmaskKnob, knobInfo (kUnmask), false, true, true);   // hero
        const float sd = juce::jlimit (0.0f, 1.0f, (proc.sidechainLevelDb() + 60.0f) / 60.0f);
        g.setColour (juce::Colour (0xff57c07d).withAlpha (0.35f + 0.5f * sd));
        g.fillEllipse (l.unmaskKnob.getRight() - 7.0f, l.unmaskKnob.getY() + 3.0f, 6.0f, 6.0f);
    }

    // The EQ panel.
    drawCurvePanel (g, l, true);

    // Below the panel (priority): the Dynamic-EQ knob row for a selected dynamic
    // band, else the Resonance Sharpness knob when Auto-Resonance is on, else the
    // seven-seg selected-frequency readout.
    const bool resonOn = proc.apvts.getRawParameterValue ("resonance")->load() > 0.5f;
    if (dynSel || specSel)
    {
        g.setColour ((specSel ? specViolet : ktRed).withAlpha (0.85f));
        g.setFont (hudFont (juce::jmax (6.0f, H * 0.02f), false, 0.24f));
        g.drawText (juce::String::fromUTF8 (specSel ? "SPECTRAL  \xe2\x80\xa2  BAND " : "DYNAMIC  \xe2\x80\xa2  BAND ") + juce::String (sel + 1),
                    juce::Rectangle<float> (W * 0.3f, H * 0.72f, W * 0.4f, H * 0.028f), juce::Justification::centred);
    }
    else if (resonOn)
    {
        g.setColour (amber.withAlpha (0.85f));
        g.setFont (hudFont (juce::jmax (6.0f, H * 0.02f), false, 0.24f));
        g.drawText ("AUTO RESONANCE", juce::Rectangle<float> (W * 0.3f, H * 0.72f, W * 0.4f, H * 0.028f), juce::Justification::centred);
        drawKnob (g, l.resSharpKnob, knobInfo (kResSharp), false, true);
    }
    else
    {
        g.setColour (labelColour.withAlpha (0.65f));
        g.setFont (hudFont (juce::jmax (6.0f, H * 0.02f), false, 0.2f));
        g.drawText ("SEL FREQ", juce::Rectangle<float> (l.sevenSeg.getX(), l.sevenSeg.getY() - H * 0.03f, l.sevenSeg.getWidth(), H * 0.028f),
                    juce::Justification::centred);
        drawSevenSeg (g, l.sevenSeg, hasSel ? juce::String (juce::roundToInt (proc.getBand (sel).freq)) : juce::String ("    "),
                      hasSel ? ktBlueBright : ktBlueDim);
    }

    // Chips.
    const bool bypassed = proc.apvts.getRawParameterValue ("bypass")->load() > 0.5f;
    const bool autoGainOn = proc.apvts.getRawParameterValue ("autoGain")->load() > 0.5f;
    drawChip (g, l.bypassChip, "BYPASS", bypassed ? ktRed : ktBlue, bypassed);
    drawChip (g, l.abChip,     "ADD",    ktBlue, false);
    drawChip (g, l.dynChip,    "DYN",    dynSel ? ktRed : ktBlue, dynSel);
    drawChip (g, l.flatChip,   "FLAT",   ktBlue, false);
    const bool spectralOn = proc.apvts.getRawParameterValue ("spectral")->load() > 0.5f;
    drawChip (g, l.gainChip,   "A.GAIN", autoGainOn ? ktRed : ktBlue, autoGainOn);
    drawChip (g, l.matchChip,  "MATCH",  ktBlue, false);
    drawChip (g, l.spectralChip, "LINEAR", spectralOn ? ktRed : ktBlue, spectralOn);   // global linear-phase mode
    drawChip (g, l.modeChip,   "CLASSIC", ktRed, false);

    // Version marker.
    g.setColour (labelColour.withAlpha (0.45f));
    g.setFont (hudFont (juce::jmax (7.0f, H * 0.022f), false, 0.1f));
    g.drawText ("v1.0", juce::Rectangle<float> (W * 0.5f - W * 0.05f, H * 0.955f, W * 0.1f, H * 0.035f), juce::Justification::centred);

    // Materialize scan line.
    if (reveal < 1.0f)
    {
        g.setGradientFill (juce::ColourGradient (ktBlueBright.withAlpha (0.0f), 0.0f, scanY - H * 0.12f,
                                                 ktBlueBright.withAlpha (0.22f), 0.0f, scanY, false));
        g.fillRect (0.0f, scanY - H * 0.12f, W, H * 0.12f);
        g.setColour (ktBlueBright);
        g.fillRect (0.0f, scanY - 1.5f, W, 3.0f);
    }
}

// ---------------- CLASSIC ----------------

void UrielAudioProcessorEditor::paintClassic (juce::Graphics& g, const Layout& l)
{
    const auto B = getLocalBounds().toFloat();
    const float W = B.getWidth(), H = B.getHeight();
    g.fillAll (classicBg);

    g.setColour (classicText);
    g.setFont (hudFont (juce::jmax (8.0f, H * 0.030f), true, 0.16f));
    g.drawText ("WOLF URIEL EQ", juce::Rectangle<float> (W * 0.045f, H * 0.05f, W * 0.5f, H * 0.06f), juce::Justification::centredLeft);
    g.setColour (classicLabel);
    g.setFont (hudFont (juce::jmax (7.0f, H * 0.02f), false, 0.05f));
    const auto dbTxt = [] (float db) { return db <= -119.0f ? juce::String ("--") : juce::String (db, 1); };
    g.drawText ("IN " + dbTxt (inSmooth) + "   OUT " + dbTxt (outSmooth) + "   LUFS " + dbTxt (lufsSmooth),
                juce::Rectangle<float> (W * 0.5f, H * 0.05f, W * 0.45f, H * 0.06f), juce::Justification::centredRight);
    drawPresetBar (g, l, false);

    const int sel = proc.getSelectedBand();
    const bool hasSel = sel >= 0 && proc.getBand (sel).active;
    const bool dynSel = hasSel && proc.getBand (sel).dynamic;
    const bool specSel = hasSel && proc.getBand (sel).spectral;
    const bool tickKnob[kNumKnobs] = { true, false, false, true, true, false, false, true, false, false, false, false };
    for (int i = 0; i < kNumKnobs; ++i)
    {
        if (i >= kDynThresh && ! (dynSel || specSel)) continue;
        drawKnob (g, l.knob[i], knobInfo (i), tickKnob[i], false);
    }
    if (proc.sidechainActive())
        drawKnob (g, l.unmaskKnob, knobInfo (kUnmask), false, false, true);  // hero
    if (! (dynSel || specSel) && proc.apvts.getRawParameterValue ("resonance")->load() > 0.5f)
        drawKnob (g, l.resSharpKnob, knobInfo (kResSharp), false, false);

    drawCurvePanel (g, l, false);

    g.setColour (classicLabel);
    g.setFont (hudFont (juce::jmax (8.0f, H * 0.03f), true, 0.0f));
    if (dynSel || specSel)
        g.drawText ((specSel ? "SPECTRAL BAND " : "DYNAMIC BAND ") + juce::String (sel + 1),
                    juce::Rectangle<float> (W * 0.3f, H * 0.72f, W * 0.4f, H * 0.028f), juce::Justification::centred);
    else
        g.drawText (hasSel ? ("SELECTED: " + freqLabel (proc.getBand (sel).freq) + " Hz") : juce::String ("NO BAND SELECTED"),
                    l.sevenSeg.expanded (l.sevenSeg.getWidth() * 0.4f, 0.0f), juce::Justification::centred);

    const bool bypassed = proc.apvts.getRawParameterValue ("bypass")->load() > 0.5f;
    const bool autoGainOn = proc.apvts.getRawParameterValue ("autoGain")->load() > 0.5f;
    drawChip (g, l.bypassChip, "BYPASS", bypassed ? juce::Colour (0xffe0564f) : classicLabel, bypassed);
    drawChip (g, l.abChip,     "ADD",   classicLabel, false);
    drawChip (g, l.dynChip,    "DYN",   dynSel ? juce::Colour (0xffe0564f) : classicLabel, dynSel);
    drawChip (g, l.flatChip,   "FLAT",  classicLabel, false);
    const bool spectralOn = proc.apvts.getRawParameterValue ("spectral")->load() > 0.5f;
    drawChip (g, l.gainChip,   "A.GAIN",autoGainOn ? juce::Colour (0xffe0564f) : classicLabel, autoGainOn);
    drawChip (g, l.matchChip,  "MATCH", classicLabel, false);
    drawChip (g, l.spectralChip, "LINEAR", spectralOn ? juce::Colour (0xffe0564f) : classicLabel, spectralOn);
    drawChip (g, l.modeChip,   "HYPERFUTURE",  classicLabel, false);

    g.setColour (classicLabel.withAlpha (0.5f));
    g.setFont (hudFont (juce::jmax (7.0f, H * 0.022f), false, 0.1f));
    g.drawText ("v1.0", juce::Rectangle<float> (W * 0.5f - W * 0.05f, H * 0.955f, W * 0.1f, H * 0.035f), juce::Justification::centred);
}

// ---------------- interaction ----------------

// Filter-type-only submenu, opened from the HUD's shape glyph.
void UrielAudioProcessorEditor::showShapeMenu (int band)
{
    if (band < 0) return;
    juce::PopupMenu menu;
    static const char* names[7] = { "Bell", "Low Shelf", "High Shelf", "Low Cut", "High Cut", "Notch", "Band Pass" };
    const auto cur = proc.getBand (band).type;
    for (int i = 0; i < 7; ++i) menu.addItem (i + 1, names[i], true, i == cur);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                        [this, band] (int r) { applyBandMenu (band, r); });
}

// The full FabFilter-Pro-Q-style band menu (right-click a node, or the HUD's
// caret). Enable/disable, invert, dynamic, spectral, shape/slope/placement
// submenus, and cut/copy/paste/split/delete.
void UrielAudioProcessorEditor::showTypeMenu (int band)
{
    if (band < 0) return;
    const auto b = proc.getBand (band);
    juce::PopupMenu menu;

    menu.addItem (210, b.enabled ? "Disable" : "Enable");
    menu.addItem (211, "Invert Gain", std::abs (b.gainDb) > 0.001f);
    menu.addItem (200, "Make Dynamic", true, b.dynamic);
    menu.addItem (212, "Make Spectral", true, b.spectral);   // per-band spectral dynamics
    menu.addSeparator();

    juce::PopupMenu shape;
    static const char* names[7] = { "Bell", "Low Shelf", "High Shelf", "Low Cut", "High Cut", "Notch", "Band Pass" };
    for (int i = 0; i < 7; ++i) shape.addItem (i + 1, names[i], true, i == b.type);
    menu.addSubMenu ("Shape", shape);

    juce::PopupMenu slope;
    static const char* slopes[7] = { "12 dB/oct", "6 dB/oct", "24 dB/oct", "36 dB/oct",
                                     "48 dB/oct", "72 dB/oct", "96 dB/oct (Brickwall)" };
    const bool isCut = (b.type == (int) UrielFilterType::lowCut || b.type == (int) UrielFilterType::highCut);
    for (int i = 0; i < 7; ++i) slope.addItem (100 + i, slopes[i], isCut, i == b.slope);
    menu.addSubMenu ("Slope", slope);

    juce::PopupMenu chan;
    static const char* chans[5] = { "Stereo", "Left", "Right", "Mid", "Side" };
    for (int i = 0; i < 5; ++i) chan.addItem (300 + i, chans[i], true, i == b.routing);
    menu.addSubMenu ("Stereo Placement", chan);
    menu.addSeparator();

    menu.addItem (220, "Cut");
    menu.addItem (221, "Copy");
    menu.addItem (222, "Paste", gBandClipboardValid);
    menu.addSeparator();
    menu.addItem (223, "Split");
    menu.addItem (224, "Delete");

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                        [this, band] (int r) { applyBandMenu (band, r); });
}

void UrielAudioProcessorEditor::applyBandMenu (int band, int r)
{
    if (r <= 0 || band < 0) return;
    auto b = proc.getBand (band);
    if (! b.active) return;

    switch (r)
    {
        case 210: b.enabled = ! b.enabled; proc.setBand (band, b); break;   // Disable / Enable
        case 211: b.gainDb  = -b.gainDb;   proc.setBand (band, b); break;   // Invert Gain
        case 200:                                                           // Make Dynamic
            b.dynamic = ! b.dynamic;
            if (b.dynamic) { b.spectral = false; if (b.range == 0.0f) b.range = -6.0f; }
            proc.setBand (band, b);
            break;
        case 212:                                                           // Make Spectral (per-band)
            b.spectral = ! b.spectral;
            if (b.spectral)
            {
                b.dynamic = false;                        // dynamic XOR spectral
                if (b.range == 0.0f)      b.range = -8.0f;
                if (b.threshold == -24.0f) b.threshold = -60.0f;   // lower floor so real peaks trigger
            }
            proc.setBand (band, b);
            break;
        case 220:                                                           // Cut
            gBandClipboard = b; gBandClipboardValid = true;
            proc.removeBand (band);
            if (proc.getSelectedBand() == band) proc.setSelectedBand (-1);
            if (proc.getSoloBand() == band)     proc.setSoloBand (-1);
            break;
        case 221: gBandClipboard = b; gBandClipboardValid = true; break;    // Copy
        case 222:                                                           // Paste
            if (gBandClipboardValid)
            {
                auto c = gBandClipboard; c.active = true;
                const int idx = proc.addBand (c);
                if (idx >= 0) proc.setSelectedBand (idx);
            }
            break;
        case 223:                                                           // Split
        {
            // Two half-gain copies a third-octave either side: their sum
            // re-creates roughly the original shape, now with two handles.
            const bool shapeable = (b.type == (int) UrielFilterType::bell
                                 || b.type == (int) UrielFilterType::lowShelf
                                 || b.type == (int) UrielFilterType::highShelf);
            auto lo = b, hi = b;
            if (shapeable) { lo.gainDb = hi.gainDb = b.gainDb * 0.5f; }
            lo.freq = juce::jlimit (20.0f, 20000.0f, b.freq / 1.12f);
            hi.freq = juce::jlimit (20.0f, 20000.0f, b.freq * 1.12f);
            proc.setBand (band, lo);
            const int idx = proc.addBand (hi);
            if (idx >= 0) proc.setSelectedBand (idx);
            break;
        }
        case 224:                                                           // Delete
            proc.removeBand (band);
            if (proc.getSelectedBand() == band) proc.setSelectedBand (-1);
            if (proc.getSoloBand() == band)     proc.setSoloBand (-1);
            break;
        default:
            if (r >= 300 && r < 305)      b.routing = r - 300;              // Stereo Placement
            else if (r >= 100 && r < 107) b.slope   = r - 100;             // Slope
            else if (r >= 1 && r <= 7)    b.type    = r - 1;               // Shape
            else return;
            proc.setBand (band, b);
            break;
    }
    repaint();
}

// ---------------- floating node HUD ----------------

UrielAudioProcessorEditor::HudLayout
UrielAudioProcessorEditor::hudLayout (int band, const Layout& l) const
{
    HudLayout h;
    const auto r = l.curve;
    const auto b = proc.getBand (band);
    const float cx = freqToX (b.freq, r);
    const float cy = gainToY (juce::jlimit (-kGainRangeDb, kGainRangeDb, (float) b.gainDb), r);

    const float w   = juce::jlimit (150.0f, 244.0f, r.getWidth() * 0.27f);
    const float ht  = juce::jlimit (62.0f, 104.0f, r.getHeight() * 0.24f);
    const float gap = 15.0f;

    // A dynamic/spectral band draws a "breathing" range overlay in the direction
    // of its range; keep the HUD on the OPPOSITE side so it never covers it.
    // Otherwise prefer sitting below, flipping above only to stay on-panel.
    const bool breathes = (b.dynamic || b.spectral) && std::abs (b.range) > 0.01f;
    if (breathes && b.range < 0.0f)      { h.above = true;  }   // range dips down -> HUD up
    else if (breathes && b.range > 0.0f) { h.above = false; }   // range lifts up  -> HUD down
    else                                 { h.above = (cy + gap + ht > r.getBottom() - 4.0f); }
    float top = h.above ? (cy - gap - ht) : (cy + gap);
    top  = juce::jlimit (r.getY() + 4.0f, r.getBottom() - ht - 4.0f, top);
    const float left = juce::jlimit (r.getX() + 4.0f, r.getRight() - w - 4.0f, cx - w * 0.5f);
    h.panel = { left, top, w, ht };

    const auto in = h.panel.reduced (w * 0.055f, ht * 0.11f);
    const float bs   = juce::jmin (in.getHeight() * 0.30f, 20.0f);   // button square
    const float row0 = in.getY();
    const float row2 = in.getBottom() - bs;

    h.power = { in.getX(),            row0, bs, bs };
    h.close = { in.getRight() - bs,   row0, bs, bs };
    h.solo  = { in.getRight() - bs * 2.25f, row0, bs, bs };
    h.freq  = { h.power.getRight() + 4.0f, row0 - 1.0f,
                h.solo.getX() - h.power.getRight() - 8.0f, bs + 2.0f };

    h.gain  = { in.getX() + in.getWidth() * 0.10f, in.getCentreY() - bs * 0.62f,
                in.getWidth() * 0.80f, bs * 1.24f };

    h.shape = { in.getX(),            row2, bs, bs };
    h.menu  = { in.getRight() - bs,   row2, bs, bs };
    h.q     = { h.shape.getRight() + 4.0f, row2 - 1.0f,
                h.menu.getX() - h.shape.getRight() - 8.0f, bs + 2.0f };
    return h;
}

void UrielAudioProcessorEditor::drawPowerIcon (juce::Graphics& g, juce::Rectangle<float> rect, juce::Colour col) const
{
    const auto c = rect.getCentre();
    const float rr = juce::jmin (rect.getWidth(), rect.getHeight()) * 0.32f;
    g.setColour (col);
    juce::Path arc;                                  // ring with a gap at 12 o'clock
    arc.addCentredArc (c.x, c.y, rr, rr, 0.0f,
                       juce::degreesToRadians (38.0f), juce::degreesToRadians (322.0f), true);
    g.strokePath (arc, juce::PathStrokeType (1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    g.drawLine (c.x, c.y - rr - 1.5f, c.x, c.y - rr * 0.1f, 1.5f);
}

void UrielAudioProcessorEditor::drawPhonesIcon (juce::Graphics& g, juce::Rectangle<float> rect, juce::Colour col) const
{
    const auto c = rect.getCentre();
    const float w = rect.getWidth() * 0.72f, hh = rect.getHeight() * 0.62f;
    g.setColour (col);
    juce::Path band;                                 // headband over the top
    band.addCentredArc (c.x, c.y + hh * 0.12f, w * 0.5f, hh * 0.5f, 0.0f,
                        juce::degreesToRadians (-68.0f), juce::degreesToRadians (68.0f), true);
    g.strokePath (band, juce::PathStrokeType (1.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    const float cw = w * 0.24f, ch = hh * 0.5f;      // two earcups
    g.fillRoundedRectangle (c.x - w * 0.5f - cw * 0.35f, c.y + hh * 0.04f, cw, ch, 1.6f);
    g.fillRoundedRectangle (c.x + w * 0.5f - cw * 0.65f, c.y + hh * 0.04f, cw, ch, 1.6f);
}

void UrielAudioProcessorEditor::drawCloseIcon (juce::Graphics& g, juce::Rectangle<float> rect, juce::Colour col) const
{
    const auto in = rect.reduced (rect.getWidth() * 0.32f, rect.getHeight() * 0.32f);
    g.setColour (col);
    g.drawLine (in.getX(), in.getY(), in.getRight(), in.getBottom(), 1.6f);
    g.drawLine (in.getX(), in.getBottom(), in.getRight(), in.getY(), 1.6f);
}

void UrielAudioProcessorEditor::drawShapeIcon (juce::Graphics& g, juce::Rectangle<float> rect, int type, juce::Colour col) const
{
    const auto in = rect.reduced (rect.getWidth() * 0.14f, rect.getHeight() * 0.30f);
    const float x0 = in.getX(), x1 = in.getRight(), xm = in.getCentreX();
    const float yt = in.getY(), yb = in.getBottom(), ym = in.getCentreY();
    juce::Path p;
    switch ((UrielFilterType) type)
    {
        case UrielFilterType::bell:
            p.startNewSubPath (x0, yb); p.quadraticTo (xm, yt - in.getHeight() * 0.5f, x1, yb); break;
        case UrielFilterType::lowShelf:
            p.startNewSubPath (x0, yt); p.lineTo (xm, yt); p.lineTo (xm, yb); p.lineTo (x1, yb); break;
        case UrielFilterType::highShelf:
            p.startNewSubPath (x0, yb); p.lineTo (xm, yb); p.lineTo (xm, yt); p.lineTo (x1, yt); break;
        case UrielFilterType::lowCut:
            p.startNewSubPath (x0, yb); p.lineTo (xm * 0.9f + x0 * 0.1f, yb); p.lineTo (x1, yt); break;
        case UrielFilterType::highCut:
            p.startNewSubPath (x0, yt); p.lineTo (xm, yt); p.lineTo (x1, yb); break;
        case UrielFilterType::notch:
            p.startNewSubPath (x0, yt); p.lineTo (xm, yb); p.lineTo (x1, yt); break;
        case UrielFilterType::bandPass:
        default:
            p.startNewSubPath (x0, yb); p.lineTo (xm, yt); p.lineTo (x1, yb); break;
    }
    g.setColour (col);
    g.strokePath (p, juce::PathStrokeType (1.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    (void) ym;
}

void UrielAudioProcessorEditor::drawNodeHud (juce::Graphics& g, const Layout& l)
{
    const int sel = proc.getSelectedBand();
    if (sel < 0) return;
    const auto b = proc.getBand (sel);
    if (! b.active) return;

    const bool tron = (mode() == UiMode::tron);
    const auto h = hudLayout (sel, l);
    const auto r = l.curve;

    const float cx = freqToX (b.freq, r);
    const float cy = gainToY (juce::jlimit (-kGainRangeDb, kGainRangeDb, (float) bandDisplayGainDb (sel)), r);   // live node

    const auto accent = ! b.enabled ? juce::Colour (0xff8a94a0)
                      : (b.gainDb < -0.05 ? ktRed : (tron ? ktBlueBright : juce::Colour (0xff3f6fae)));
    const auto value  = (tron ? valueColour : juce::Colour (classicText)).withAlpha (b.enabled ? 1.0f : 0.6f);

    // Stem from node to panel.
    g.setColour (accent.withAlpha (0.45f));
    g.drawLine (cx, cy, h.panel.getCentreX(), h.above ? h.panel.getBottom() : h.panel.getY(), 1.2f);

    // Panel.
    g.setColour ((tron ? tronBg : classicPanel).withAlpha (0.98f));
    g.fillRoundedRectangle (h.panel, 6.0f);
    g.setColour (accent.withAlpha (0.55f));
    g.drawRoundedRectangle (h.panel, 6.0f, 1.2f);

    // Faint field backings so the three readouts read as editable.
    const auto fieldBg = (tron ? ktBlue : juce::Colour (classicLine)).withAlpha (0.10f);
    for (auto fr : { h.freq, h.gain, h.q }) { g.setColour (fieldBg); g.fillRoundedRectangle (fr, 3.0f); }

    // Power (enable/disable).
    drawPowerIcon (g, h.power, b.enabled ? (tron ? ktBlueBright : accent) : juce::Colour (0xff707a86));
    // Solo (headphones) — amber when this band is soloed.
    drawPhonesIcon (g, h.solo, proc.getSoloBand() == sel ? amber : (tron ? labelColour : juce::Colour (classicLabel)));
    // Close (delete).
    drawCloseIcon (g, h.close, (tron ? labelColour : juce::Colour (classicLabel)));
    // Shape glyph (opens the Shape submenu).
    drawShapeIcon (g, h.shape, b.type, accent);
    // Menu caret (opens the full band menu).
    {
        const auto mc = h.menu.reduced (h.menu.getWidth() * 0.28f, h.menu.getHeight() * 0.36f);
        juce::Path tri; tri.addTriangle (mc.getX(), mc.getY(), mc.getRight(), mc.getY(), mc.getCentreX(), mc.getBottom());
        g.setColour ((tron ? labelColour : juce::Colour (classicLabel))); g.fillPath (tri);
    }

    auto fHz = [] (float f) { return f >= 1000.0f ? juce::String (f / 1000.0f, 2) + " kHz"
                                                  : juce::String (f, 2) + " Hz"; };

    // Frequency / Gain / Q readouts (hidden individually while being typed into).
    if (hudEditField != 0)
    {
        g.setColour (value);
        g.setFont (hudFont (juce::jmax (9.0f, h.freq.getHeight() * 0.58f), true, 0.0f, true));
        g.drawText (fHz (b.freq), h.freq, juce::Justification::centred);
    }
    if (hudEditField != 1)
    {
        g.setColour (b.enabled && b.gainDb < -0.05 ? ktRed.brighter (0.2f) : value);
        g.setFont (hudFont (juce::jmax (11.0f, h.gain.getHeight() * 0.62f), true, 0.0f, true));
        g.drawText ((b.gainDb >= 0 ? "+" : "") + juce::String (b.gainDb, 2) + " dB", h.gain, juce::Justification::centred);
    }
    if (hudEditField != 2)
    {
        g.setColour (value.withMultipliedAlpha (0.92f));
        g.setFont (hudFont (juce::jmax (9.0f, h.q.getHeight() * 0.56f), false, 0.0f, true));
        g.drawText ("Q " + juce::String (b.q, 3), h.q, juce::Justification::centred);
    }
}

void UrielAudioProcessorEditor::beginHudEdit (int field)
{
    const int sel = proc.getSelectedBand();
    if (sel < 0 || ! proc.getBand (sel).active) return;
    const auto b = proc.getBand (sel);
    const auto h = hudLayout (sel, computeLayout());
    const auto fr = field == 0 ? h.freq : field == 1 ? h.gain : h.q;

    hudEditField = field;
    const juce::String txt = field == 0 ? juce::String (b.freq, 2)
                           : field == 1 ? juce::String (b.gainDb, 2)
                                        : juce::String (b.q, 3);
    nodeValueEditor.setBounds (fr.toNearestInt());
    nodeValueEditor.applyFontToAllText (hudFont (juce::jmax (9.0f, fr.getHeight() * 0.6f), true, 0.0f, true));
    nodeValueEditor.setText (txt, juce::dontSendNotification);
    nodeValueEditor.setVisible (true);
    nodeValueEditor.grabKeyboardFocus();
    nodeValueEditor.selectAll();
    repaint();
}

void UrielAudioProcessorEditor::commitHudEdit()
{
    if (hudEditField < 0) return;
    const int field = hudEditField;
    hudEditField = -1;                               // guard against re-entrant onFocusLost
    nodeValueEditor.setVisible (false);

    const int sel = proc.getSelectedBand();
    if (sel >= 0 && proc.getBand (sel).active)
    {
        auto b = proc.getBand (sel);
        const float v = nodeValueEditor.getText().getFloatValue();
        if      (field == 0) b.freq   = juce::jlimit (20.0f, 20000.0f, v);
        else if (field == 1) b.gainDb = juce::jlimit (-kGainRangeDb, kGainRangeDb, v);
        else                 b.q      = juce::jlimit (0.1f, 10.0f, v);
        proc.setBand (sel, b);
    }
    repaint();
}

void UrielAudioProcessorEditor::mouseDown (const juce::MouseEvent& e)
{
    const auto l = computeLayout();
    const auto pos = e.position;

    // Floating node HUD (selected band) takes clicks first.
    {
        const int sel = proc.getSelectedBand();
        if (sel >= 0 && proc.getBand (sel).active)
        {
            const auto h = hudLayout (sel, l);
            if (h.panel.contains (pos))
            {
                if (e.mods.isPopupMenu()) { showTypeMenu (sel); return; }
                auto b = proc.getBand (sel);
                if (h.power.contains (pos)) { b.enabled = ! b.enabled; proc.setBand (sel, b); repaint(); return; }
                if (h.solo.contains (pos))  { proc.setSoloBand (proc.getSoloBand() == sel ? -1 : sel); repaint(); return; }
                if (h.close.contains (pos))
                {
                    proc.removeBand (sel);
                    if (proc.getSoloBand() == sel) proc.setSoloBand (-1);
                    proc.setSelectedBand (-1); repaint(); return;
                }
                if (h.menu.contains (pos))  { showTypeMenu (sel);  return; }
                if (h.shape.contains (pos)) { showShapeMenu (sel); return; }
                if (h.freq.contains (pos))  { draggingHudField = 0; hudDragStartFreq = b.freq;   return; }
                if (h.gain.contains (pos))  { draggingHudField = 1; hudDragStartGain = b.gainDb; return; }
                if (h.q.contains (pos))     { draggingHudField = 2; hudDragStartQ    = b.q;      return; }
                return;                                       // consume other clicks inside the panel
            }
        }
    }

    // Right-click / ctrl-click on a node -> full band menu.
    if (e.mods.isPopupMenu())
    {
        const int node = nodeAt (pos, l);
        if (node >= 0) { proc.setSelectedBand (node); showTypeMenu (node); }
        return;
    }

    // Preset bar.
    {
        const int nP = UrielAudioProcessor::getFactoryPresetNames().size();
        if (l.presetPrev.contains (pos)) { currentPreset = (currentPreset + nP - 1) % nP; proc.loadFactoryPreset (currentPreset); repaint(); return; }
        if (l.presetNext.contains (pos)) { currentPreset = (currentPreset + 1) % nP; proc.loadFactoryPreset (currentPreset); repaint(); return; }
        if (l.presetName.contains (pos)) { showPresetMenu(); return; }
    }

    // Knobs.
    for (int i = 0; i < kNumKnobs; ++i)
        if (l.knob[i].contains (pos) && knobInfo (i).enabled)
        {
            draggingKnob = i;
            knobStart01 = knobInfo (i).v01;
            if (auto* param = paramForKnob (i)) param->beginChangeGesture();
            return;
        }
    if (proc.sidechainActive() && l.unmaskKnob.contains (pos))
    {
        draggingKnob = kUnmask;
        knobStart01 = knobInfo (kUnmask).v01;
        if (auto* param = paramForKnob (kUnmask)) param->beginChangeGesture();
        return;
    }
    {
        const int s = proc.getSelectedBand();
        const bool dynSel = s >= 0 && proc.getBand (s).active && (proc.getBand (s).dynamic || proc.getBand (s).spectral);
        const bool resonOn = proc.apvts.getRawParameterValue ("resonance")->load() > 0.5f;
        if (! dynSel && resonOn && l.resSharpKnob.contains (pos))
        {
            draggingKnob = kResSharp;
            knobStart01 = knobInfo (kResSharp).v01;
            if (auto* param = paramForKnob (kResSharp)) param->beginChangeGesture();
            return;
        }
    }

    // Chips.
    if (l.bypassChip.contains (pos))
    {
        if (auto* bp = proc.apvts.getParameter ("bypass"))
            bp->setValueNotifyingHost (bp->getValue() > 0.5f ? 0.0f : 1.0f);
        repaint(); return;
    }
    if (l.flatChip.contains (pos))
    {
        for (int i = 0; i < UrielAudioProcessor::kMaxBands; ++i) proc.removeBand (i);
        proc.setSelectedBand (-1); proc.setSoloBand (-1); repaint(); return;
    }
    if (l.abChip.contains (pos))                          // "ADD" — new bell at panel centre
    {
        const int idx = proc.addBand ({ true, 1000.0f, 0.0f, 1.0f, (int) UrielFilterType::bell, 0, 0 });
        if (idx >= 0) proc.setSelectedBand (idx);
        repaint(); return;
    }
    if (l.dynChip.contains (pos))                         // "DYN" — toggle dynamic on the selected band
    {
        const int s = proc.getSelectedBand();
        if (s >= 0 && proc.getBand (s).active)
        {
            auto b = proc.getBand (s);
            b.dynamic = ! b.dynamic;
            if (b.dynamic) { b.spectral = false; if (b.range == 0.0f) b.range = -6.0f; }   // XOR spectral; audible default
            proc.setBand (s, b);
        }
        repaint(); return;
    }
    if (l.gainChip.contains (pos))                        // "A.GAIN" — auto-gain toggle
    {
        if (auto* ag = proc.apvts.getParameter ("autoGain"))
            ag->setValueNotifyingHost (ag->getValue() > 0.5f ? 0.0f : 1.0f);
        repaint(); return;
    }
    if (l.matchChip.contains (pos))                       // "MATCH" — flatten to current spectrum
    {
        generateMatchBands();
        repaint(); return;
    }
    if (l.spectralChip.contains (pos))                    // "SPECTRAL" — linear-phase FFT EQ mode
    {
        if (auto* sp = proc.apvts.getParameter ("spectral"))
        {
            const bool turningOn = sp->getValue() <= 0.5f;
            sp->setValueNotifyingHost (turningOn ? 1.0f : 0.0f);
            if (turningOn) proc.refreshSpectralGains();   // make sure the curve is loaded
        }
        repaint(); return;
    }
    if (l.modeChip.contains (pos))
    {
        const int next = proc.getUiMode() == 0 ? 1 : 0;
        proc.setUiMode (next);
        if (next == 0) introTicks = 0;                    // replay the materialize sweep
        resized(); repaint(); return;
    }

    // Curve panel: select/drag a node, or (on empty space) arm a deferred add —
    // a drag then creates a bell to place; a double-click creates a cut instead.
    // Cmd/Ctrl-click "grabs" the nearest spectrum peak into a new bell.
    if (l.curve.contains (pos))
    {
        const int node = nodeAt (pos, l);
        if (node >= 0) { proc.setSelectedBand (node); draggingBand = node; draggingBandStartGain = proc.getBand (node).gainDb; }
        else if (e.mods.isCommandDown() || e.mods.isCtrlDown())
        {
            const double clickF = xToFreq (pos.x, l.curve);
            const double f = nearestSpectrumPeakFreq (clickF);
            const int idx = proc.addBand ({ true, (float) f, 0.0f, 3.0f, (int) UrielFilterType::bell, 0, 0 });
            if (idx >= 0) { proc.setSelectedBand (idx); draggingBand = idx; draggingBandStartGain = 0.0f; }
        }
        else { pendingAdd = true; pendingAddPos = pos; }
        repaint();
        return;
    }
}

void UrielAudioProcessorEditor::mouseDrag (const juce::MouseEvent& e)
{
    // HUD field drag-nudge (freq / gain / Q). Shift = fine.
    if (draggingHudField >= 0)
    {
        const int sel = proc.getSelectedBand();
        if (sel >= 0 && proc.getBand (sel).active)
        {
            auto b = proc.getBand (sel);
            const float dy = (float) e.getDistanceFromDragStartY();
            const float fine = e.mods.isShiftDown() ? 0.25f : 1.0f;
            if      (draggingHudField == 0) b.freq   = juce::jlimit (20.0f, 20000.0f, hudDragStartFreq * std::exp (-dy * 0.005f * fine));
            else if (draggingHudField == 1) b.gainDb = juce::jlimit (-kGainRangeDb, kGainRangeDb, hudDragStartGain - dy * 0.1f * fine);
            else                            b.q      = juce::jlimit (0.1f, 10.0f, hudDragStartQ * std::exp (-dy * 0.01f * fine));
            proc.setBand (sel, b);
            repaint();
        }
        return;
    }
    if (draggingKnob >= 0)
    {
        const float dy = (float) e.getDistanceFromDragStartY();
        applyKnob01 (draggingKnob, knobStart01 - dy / 200.0f);
        repaint();
        return;
    }
    // A drag that started on empty space creates a bell to place-and-shape.
    if (draggingBand < 0 && pendingAdd && e.getDistanceFromDragStart() > 5)
    {
        const auto l = computeLayout();
        const double f = xToFreq (pendingAddPos.x, l.curve);
        const double gdb = juce::jlimit (-kGainRangeDb, kGainRangeDb, (float) yToGain (pendingAddPos.y, l.curve));
        const int idx = proc.addBand ({ true, (float) f, (float) gdb, 1.0f, (int) UrielFilterType::bell, 0, 0 });
        if (idx >= 0) { proc.setSelectedBand (idx); draggingBand = idx; draggingBandStartGain = (float) gdb; }
        pendingAdd = false;
    }
    if (draggingBand >= 0)
    {
        const auto l = computeLayout();
        auto b = proc.getBand (draggingBand);
        b.freq   = (float) xToFreq (juce::jlimit (l.curve.getX(), l.curve.getRight(), e.position.x), l.curve);
        // Gain is delta-based (change from the drag's start), so grabbing a
        // dynamic/spectral node that's currently riding an offset doesn't snap
        // its static gain — the node keeps tracking the cursor exactly.
        const float dbPerPx = 2.0f * kGainRangeDb / juce::jmax (1.0f, l.curve.getHeight());
        b.gainDb = juce::jlimit (-kGainRangeDb, kGainRangeDb,
                                 draggingBandStartGain - (float) e.getDistanceFromDragStartY() * dbPerPx);
        proc.setBand (draggingBand, b);
        repaint();
    }
}

void UrielAudioProcessorEditor::mouseUp (const juce::MouseEvent&)
{
    if (draggingKnob >= 0)
        if (auto* param = paramForKnob (draggingKnob)) param->endChangeGesture();
    draggingKnob = -1;
    draggingBand = -1;
    draggingHudField = -1;
    pendingAdd = false;
}

void UrielAudioProcessorEditor::mouseDoubleClick (const juce::MouseEvent& e)
{
    const auto l = computeLayout();

    // Double-click a HUD value field -> type an exact number instead of deleting.
    {
        const int sel = proc.getSelectedBand();
        if (sel >= 0 && proc.getBand (sel).active)
        {
            const auto h = hudLayout (sel, l);
            if (h.freq.contains (e.position)) { beginHudEdit (0); return; }
            if (h.gain.contains (e.position)) { beginHudEdit (1); return; }
            if (h.q.contains (e.position))    { beginHudEdit (2); return; }
            if (h.panel.contains (e.position)) return;   // swallow dbl-clicks elsewhere on the panel
        }
    }

    const int node = nodeAt (e.position, l);
    if (node >= 0)                                        // double-click a node deletes it
    {
        proc.removeBand (node);
        if (proc.getSelectedBand() == node) proc.setSelectedBand (-1);
        repaint();
        return;
    }
    // Empty space: left half -> LOW CUT (high-pass), right half -> HIGH CUT
    // (low-pass), at the clicked frequency. Scroll on it steepens to brickwall.
    if (l.curve.contains (e.position))
    {
        pendingAdd = false;                              // cancel the click's armed bell-add
        const bool leftSide = e.position.x < l.curve.getCentreX();
        const double f = xToFreq (e.position.x, l.curve);
        const int type = leftSide ? (int) UrielFilterType::lowCut : (int) UrielFilterType::highCut;
        const int idx = proc.addBand ({ true, (float) f, 0.0f, 0.7071f, type, 0, (int) UrielFilterSlope::db24 });
        if (idx >= 0) proc.setSelectedBand (idx);
        repaint();
    }
}

void UrielAudioProcessorEditor::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    const auto l = computeLayout();
    int node = nodeAt (e.position, l);
    if (node < 0) node = proc.getSelectedBand();
    if (node < 0 || ! proc.getBand (node).active) return;
    auto b = proc.getBand (node);
    const bool isCut = (b.type == (int) UrielFilterType::lowCut || b.type == (int) UrielFilterType::highCut);
    if (isCut)
    {
        // Scroll steepens/relaxes a cut toward brickwall (up to 96 dB/oct).
        int p = 0;
        for (int i = 0; i < 7; ++i) if (kSlopeOrder[i] == b.slope) { p = i; break; }
        p = juce::jlimit (0, 6, p + (w.deltaY > 0 ? 1 : -1));
        b.slope = kSlopeOrder[p];
    }
    else
    {
        b.q = (float) juce::jlimit (0.1, 10.0, (double) b.q * std::exp ((double) w.deltaY * 1.5));
    }
    proc.setBand (node, b);
    repaint();
}

void UrielAudioProcessorEditor::resized()
{
    if (getWidth() > 0 && getHeight() > 0)
    {
        if ((int) circuitTraces.size() != 18) circuitTraces.resize (18);
        for (auto& t : circuitTraces)
        {
            regenTrace (t);
            t.age = juce::Random::getSystemRandom().nextFloat() * t.lifetime;
        }
    }
    if (nodeValueEditor.isVisible()) commitHudEdit();      // its anchor just moved
}
