#pragma once

#include <array>
#include <atomic>

#include <juce_audio_processors/juce_audio_processors.h>

#include "DSP/UrielKernel.h"
#include "DSP/UrielSpectralEQ.h"

// Uriel — a manual parametric EQ. The audio engine is the exact C++ kernel from
// the original AUv3 project (TPT/SVF bands, oversampled drive, parallel air
// circuit, auto-resonance, BS.1770 metering), ported unchanged; this JUCE
// wrapper adds the cross-platform plugin shell + APVTS macro parameters and the
// KeyTempo-style editor.
class UrielAudioProcessor final : public juce::AudioProcessor
{
public:
    static constexpr int kMaxBands = kUrielAUMaxManualBands;   // 24

    // One user-placed EQ node. Mirrors the kernel's per-band inputs. Owned and
    // edited on the message thread; pushed to the audio-thread kernel at block
    // boundaries (see applyPendingBands / processBlock).
    struct Band
    {
        bool  active  = false;
        float freq    = 1000.0f;
        float gainDb  = 0.0f;
        float q       = 1.0f;
        int   type    = (int) UrielFilterType::bell;
        int   routing = (int) UrielBandRouting::stereo;
        int   slope   = (int) UrielFilterSlope::db12;

        // Per-band Dynamic EQ. dynamic=false (default) keeps the band fully
        // static. rangeDb is signed: negative = duck when the band gets loud,
        // positive = lift when loud.
        bool  dynamic     = false;
        float threshold   = -24.0f;   // dB
        float range       = 0.0f;     // dB (signed)
        float attackMs    = 12.0f;
        float releaseMs   = 120.0f;

        // Per-band enable. active = slot is occupied (the node exists and is
        // drawn); enabled = the band actually processes audio. A disabled band
        // stays on the curve (greyed, still selectable/editable) but is passed
        // to the kernel as inactive. Appended last so every positional Band
        // aggregate-initializer in the codebase keeps compiling unchanged.
        bool  enabled     = true;

        // Per-band Spectral Dynamics ("Make Spectral"). Mutually exclusive with
        // `dynamic`; reuses threshold/range/attack/release. Also appended last.
        bool  spectral    = false;
    };

    UrielAudioProcessor();
    ~UrielAudioProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override                     { return true; }

    const juce::String getName() const override         { return "Wolf Uriel EQ"; }
    bool acceptsMidi() const override                   { return false; }
    bool producesMidi() const override                  { return false; }
    bool isMidiEffect() const override                  { return false; }
    double getTailLengthSeconds() const override        { return 0.0; }

    int getNumPrograms() override                       { return 1; }
    int getCurrentProgram() override                    { return 0; }
    void setCurrentProgram (int) override               {}
    const juce::String getProgramName (int) override    { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioProcessorParameter* getBypassParameter() const override { return bypassParam; }

    juce::AudioProcessorValueTreeState apvts;

    // ---- Manual bands (message-thread API used by the editor) ----
    const Band& getBand (int i) const                   { return bands[(size_t) juce::jlimit (0, kMaxBands - 1, i)]; }
    void setBand (int i, const Band& b);                // edit an existing slot
    int  addBand (const Band& b);                       // first free slot, or -1
    void removeBand (int i);
    int  activeBandCount() const;

    // ---- Analysis reads for the editor (any thread; benign meter races) ----
    struct MeterReadout { float inPeakDb, outPeakDb, lufs; };
    MeterReadout getMeters() const;
    size_t readPostSamples (float* dst, size_t n) const { return kernel.readPostSamples (dst, n); }
    double sampleRate() const                           { return currentSampleRate; }

    int resonanceNumBands() const                       { return kernel.autoResonanceNumBands(); }
    double resonanceBandFreq (int b) const              { return kernel.autoResonanceBandFreq (b); }
    double resonanceReductionDb (int b) const           { return kernel.autoResonanceBandReductionDB (b); }

    // Live per-band dynamic-EQ gain offset (dB) for the editor's breathing overlay.
    double bandDynOffsetDb (int i) const                { return kernel.manualBandDynOffsetDB (i); }

    // Cross-track unmask: live per-band ducking + whether a sidechain is present.
    int    unmaskNumBands() const                       { return kernel.unmaskNumBands(); }
    double unmaskBandFreq (int b) const                 { return kernel.unmaskBandFreq (b); }
    double unmaskBandReductionDb (int b) const          { return kernel.unmaskBandReductionDB (b); }
    float  sidechainLevelDb() const                     { return mScLevelDb.load(); }
    bool   sidechainActive() const                      { return mScLevelDb.load() > -60.0f; }

    // 0 = Tron (KeyTempo look), 1 = Classic. Persisted with the project.
    int  getUiMode() const noexcept                     { return uiMode.load (std::memory_order_relaxed); }
    void setUiMode (int m) noexcept                     { uiMode.store (m, std::memory_order_relaxed); }

    // The band the editor currently has selected (UI-only; persisted for convenience).
    int  getSelectedBand() const noexcept               { return selectedBand.load (std::memory_order_relaxed); }
    void setSelectedBand (int i) noexcept               { selectedBand.store (i, std::memory_order_relaxed); }

    // Per-band solo/listen (transient; -1 = off). Pushed to the kernel each block.
    int  getSoloBand() const noexcept                   { return soloBand.load (std::memory_order_relaxed); }
    void setSoloBand (int i) noexcept                   { soloBand.store (i, std::memory_order_relaxed); }

    // Recompute the spectral EQ's per-bin gains from the current bands (message
    // thread). Called on band edits and when Spectral mode is toggled on.
    void refreshSpectralGains();

    // Factory presets (a named bands + macro-params set).
    static juce::StringArray getFactoryPresetNames();
    void loadFactoryPreset (int index);

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout makeLayout();
    void applyPendingBands();                           // audio thread: drain edits into the kernel
    void pushMacroParams();                             // audio thread: APVTS -> kernel

    UrielAUDSPKernel kernel;
    UrielSpectralEQ spectralEQL, spectralEQR;
    double currentSampleRate = 44100.0;

    // Band edits are staged here on the message thread and applied to the kernel
    // at the top of processBlock under a try-lock, so the audio thread never
    // reads a half-written band and (almost) never blocks.
    std::array<Band, kMaxBands> bands;
    juce::SpinLock bandLock;
    std::atomic<bool> bandsDirty { true };

    std::atomic<int> lastLatency { -1 };

    // Bypass keeps the timing: the dry input is recorded every block and, when bypassed, played back delayed by the
    // latency the host is told (the same contract Halo keeps), so toggling bypass does not shift the audio.
    static constexpr int kBypassRing = 65536;      // power of two, far more than any latency plus a block
    std::array<std::vector<float>, 2> bypassRing;
    int bypassWrite = 0;

    juce::AudioParameterBool* bypassParam = nullptr;

    std::atomic<float> mInPeakDb  { -120.0f };
    std::atomic<float> mOutPeakDb { -120.0f };
    std::atomic<float> mLufs      { -120.0f };
    std::atomic<float> mScLevelDb { -120.0f };

    std::atomic<int> uiMode { 0 };
    std::atomic<int> selectedBand { -1 };
    std::atomic<int> soloBand { -1 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (UrielAudioProcessor)
};
