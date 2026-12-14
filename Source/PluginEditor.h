#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_dsp/juce_dsp.h>

#include "PluginProcessor.h"

// Uriel's editor is Uriel's DSP wearing KeyTempo's face: the same near-black
// Tron HUD — coral-red + cyan neon, angular corner frames, an animated growing-
// circuit background, patch-cable knob columns, seven-segment readout, boot-up
// materialize sweep — laid over a real, interactive parametric-EQ curve.
//
//   * TRON    — the KeyTempo look. Neon knob columns (red = tone/character,
//               blue = output + selected band), a central EQ curve + live
//               spectrum on a teal grid, draggable band nodes.
//   * CLASSIC — a calm neutral variant of the same layout (flat panels).
// A footer chip toggles them; the choice persists with the project.
class UrielAudioProcessorEditor final : public juce::AudioProcessorEditor,
                                        private juce::Timer
{
public:
    explicit UrielAudioProcessorEditor (UrielAudioProcessor&);
    ~UrielAudioProcessorEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

    // Offline snapshot helper: advance the animation N frames.
    void snapshotAdvance (int frames) { for (int i = 0; i < frames; ++i) timerCallback(); }
    void snapshotPreset (int index)   { currentPreset = index; }

private:
    enum class UiMode { tron, classic };
    UiMode mode() const;

    // Knobs: a red "character" column (left) + a blue output/band column (right),
    // then 4 Dynamic-EQ mini-knobs shown only when the selected band is dynamic.
    // The band + dyn knobs act on whichever curve node is selected.
    enum KnobRole { kDrive, kClarity, kResonance, kMix,
                    kOutput, kBandFreq, kBandGain, kBandQ,
                    kDynThresh, kDynRange, kDynAttack, kDynRelease, kNumKnobs,
                    kUnmask = kNumKnobs,             // shown only when a sidechain is present
                    kResSharp };                     // shown only when Resonance > 0

    struct Layout
    {
        juce::Rectangle<float> curve;                 // EQ display + interaction
        juce::Rectangle<float> knob[kNumKnobs];
        juce::Rectangle<float> unmaskKnob;            // top strip, sidechain-gated
        juce::Rectangle<float> resSharpKnob;          // bottom strip, resonance-gated
        juce::Rectangle<float> sevenSeg, footer;
        juce::Rectangle<float> bypassChip, flatChip, abChip, dynChip, modeChip;
        juce::Rectangle<float> gainChip, matchChip, spectralChip;
        juce::Rectangle<float> presetPrev, presetName, presetNext;
    };

    Layout computeLayout() const;

    void timerCallback() override;

    // ---- curve model ----
    void rebuildCurveIfNeeded();
    float  freqToX (double f, juce::Rectangle<float> r) const;
    double xToFreq (float x, juce::Rectangle<float> r) const;
    float  gainToY (double db, juce::Rectangle<float> r) const;
    double yToGain (float y, juce::Rectangle<float> r) const;
    // A band's live displayed gain: static gain + the current dynamic/spectral
    // offset, so the node + curve "breathe" with what the band is actually doing.
    double bandDisplayGainDb (int i) const;
    int    nodeAt (juce::Point<float> p, const Layout&) const;   // band index or -1
    void   pushSpectrum();
    double nearestSpectrumPeakFreq (double aroundFreq) const;   // spectrum-grab
    void   generateMatchBands();                                // EQ match (flatten)

    // ---- knob model ----
    struct KnobInfo { juce::String label, value; float v01; juce::Colour accent; bool enabled; };
    KnobInfo knobInfo (int role) const;
    juce::RangedAudioParameter* paramForKnob (int role) const;   // nullptr for band knobs
    void applyKnob01 (int role, float new01);

    // ---- paint ----
    void paintTron (juce::Graphics&, const Layout&);
    void paintClassic (juce::Graphics&, const Layout&);
    void drawTronBackground (juce::Graphics&, juce::Rectangle<float>);
    void drawCornerFrame (juce::Graphics&, juce::Rectangle<float>) const;
    void drawLogo (juce::Graphics&, juce::Rectangle<float>) const;
    // `hero` = the Waverazor-crowned treatment. Uriel's hero control is UNMASK:
    // it is the one thing this EQ does that a stock parametric cannot.
    void drawKnob (juce::Graphics&, juce::Rectangle<float>, const KnobInfo&, bool ticks, bool tron,
                   bool hero = false) const;
    void drawChip (juce::Graphics&, juce::Rectangle<float>, const juce::String&, juce::Colour, bool lit) const;
    void drawTriRow (juce::Graphics&, juce::Rectangle<float>, juce::Colour, bool pointRight, float level) const;
    void drawSevenSeg (juce::Graphics&, juce::Rectangle<float>, const juce::String&, juce::Colour) const;
    void drawConnector (juce::Graphics&, juce::Point<float>, juce::Point<float>, juce::Colour) const;
    void drawCurvePanel (juce::Graphics&, const Layout&, bool tron);

    // ---- animated circuit background ----
    struct CircuitTrace { std::vector<juce::Point<float>> pts; float totalLen = 0, age = 0, lifetime = 3; };
    std::vector<CircuitTrace> circuitTraces;
    void regenTrace (CircuitTrace&) const;
    void drawCircuitTraces (juce::Graphics&);

    void showTypeMenu (int band);         // full Pro-Q-style right-click menu
    void showShapeMenu (int band);        // filter-type-only submenu (HUD shape glyph)
    void applyBandMenu (int band, int r); // shared menu-result handler

    // ---- floating node HUD (Pro-Q-style band popup) ----
    // A compact panel by the selected node: power (enable), Hz / dB / Q
    // readouts, headphones (solo), close (delete), a shape glyph and a menu
    // caret. Values drag to nudge and double-click to type an exact number.
    struct HudLayout
    {
        juce::Rectangle<float> panel, power, freq, solo, close, gain, shape, q, menu;
        bool above = false;               // panel sits above the node (vs below)
    };
    HudLayout hudLayout (int band, const Layout&) const;
    void drawNodeHud (juce::Graphics&, const Layout&);
    void drawPowerIcon (juce::Graphics&, juce::Rectangle<float>, juce::Colour) const;
    void drawPhonesIcon (juce::Graphics&, juce::Rectangle<float>, juce::Colour) const;
    void drawCloseIcon (juce::Graphics&, juce::Rectangle<float>, juce::Colour) const;
    void drawShapeIcon (juce::Graphics&, juce::Rectangle<float>, int type, juce::Colour) const;

    // Inline numeric editing of a HUD field (0 = freq, 1 = gain, 2 = Q).
    juce::TextEditor nodeValueEditor;
    int   hudEditField    = -1;           // field the editor is bound to, or -1
    int   draggingHudField = -1;          // field being drag-nudged, or -1
    float hudDragStartFreq = 0.0f, hudDragStartGain = 0.0f, hudDragStartQ = 0.0f;
    void  beginHudEdit (int field);
    void  commitHudEdit();

    UrielAudioProcessor& proc;

    // curve cache (recomputed per changed band only)
    std::vector<double> displayFreqs;                 // log-spaced 20..20k
    std::vector<float>  combinedDb;                   // summed active-band response
    std::vector<std::vector<float>> perBandDb;        // [kMaxBands][nFreqs]
    std::array<juce::uint64, UrielAudioProcessor::kMaxBands> bandHashes {};
    double curveSampleRate = 0.0;

    // live spectrum
    juce::dsp::FFT fft { 11 };                        // 2048-point
    std::vector<float> fftWindow, fftScratch;
    std::vector<float> specDb;                        // smoothed, per display freq
    float scopeBuf[2048] {};

    // eased meters + animation
    float inSmooth = -120.0f, outSmooth = -120.0f, lufsSmooth = -120.0f, padLevel = 0.0f;
    int introTicks = 0, timerTicks = 0;
    float animClock = 0.0f;

    // interaction
    int draggingKnob = -1;
    float knobStart01 = 0.0f;
    int draggingBand = -1;
    float draggingBandStartGain = 0.0f;                  // static gain at drag start (delta-based drag)
    bool pendingAdd = false;                             // empty-space press: drag makes a bell
    juce::Point<float> pendingAddPos;
    int currentPreset = 0;                               // last-loaded factory preset
    void showPresetMenu();
    void drawPresetBar (juce::Graphics&, const Layout&, bool tron);

    // Ordered cut slopes for scroll-to-brickwall (gentle -> brickwall).
    static const int kSlopeOrder[7];

    static constexpr float kGainRangeDb = 24.0f;      // curve vertical half-range

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (UrielAudioProcessorEditor)
};
