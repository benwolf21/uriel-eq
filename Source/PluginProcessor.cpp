#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "DSP/UrielCurve.h"

namespace
{
    constexpr const char* kStateType = "URIEL";
}

juce::AudioProcessorValueTreeState::ParameterLayout UrielAudioProcessor::makeLayout()
{
    using namespace juce;
    AudioProcessorValueTreeState::ParameterLayout layout;

    const auto pct = [] { return AudioParameterFloatAttributes().withLabel ("%"); };

    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "mix", 1 }, "Mix",
                    NormalisableRange<float> (0.0f, 100.0f, 0.1f), 100.0f, pct()));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "output", 1 }, "Output",
                    NormalisableRange<float> (-24.0f, 24.0f, 0.1f), 0.0f,
                    AudioParameterFloatAttributes().withLabel ("dB")));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "clarity", 1 }, "Clarity",
                    NormalisableRange<float> (0.0f, 100.0f, 0.1f), 100.0f, pct()));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "drive", 1 }, "Drive",
                    NormalisableRange<float> (0.0f, 100.0f, 0.1f), 0.0f, pct()));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "resonance", 1 }, "Resonance",
                    NormalisableRange<float> (0.0f, 100.0f, 0.1f), 0.0f, pct()));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "unmask", 1 }, "Unmask",
                    NormalisableRange<float> (0.0f, 100.0f, 0.1f), 0.0f, pct()));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "resSharpness", 1 }, "Res Sharpness",
                    NormalisableRange<float> (0.0f, 100.0f, 0.1f), 50.0f, pct()));
    layout.add (std::make_unique<AudioParameterChoice> (ParameterID { "oversampling", 1 }, "Oversampling",
                    StringArray { "Off", "2x", "4x", "8x", "16x" }, 4));
    layout.add (std::make_unique<AudioParameterBool> (ParameterID { "autoGain", 1 }, "Auto Gain", false));
    layout.add (std::make_unique<AudioParameterBool> (ParameterID { "spectral", 1 }, "Spectral", false));
    layout.add (std::make_unique<AudioParameterBool> (ParameterID { "bypass", 1 }, "Bypass", false));

    return layout;
}

UrielAudioProcessor::UrielAudioProcessor()
    : AudioProcessor (BusesProperties()
          .withInput  ("Input",     juce::AudioChannelSet::stereo(), true)
          .withInput  ("Sidechain", juce::AudioChannelSet::stereo(), false)
          .withOutput ("Output",    juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, kStateType, makeLayout())
{
    bypassParam = dynamic_cast<juce::AudioParameterBool*> (apvts.getParameter ("bypass"));
    bands.fill ({});
}

UrielAudioProcessor::~UrielAudioProcessor() = default;

void UrielAudioProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;
    kernel.setMaximumFramesToRender ((AUAudioFrameCount) juce::jmax (1, samplesPerBlock));
    kernel.initialize (sampleRate);
    // Apply the host oversampling setting before reporting the initial latency.
    pushMacroParams();
    for (auto& ring : bypassRing) ring.assign ((size_t) kBypassRing, 0.0f);
    bypassWrite = 0;
    spectralEQL.reset();
    spectralEQR.reset();
    refreshSpectralGains();
    bandsDirty.store (true, std::memory_order_release);
    const bool spectral = apvts.getRawParameterValue ("spectral")->load() > 0.5f;
    const int lat = kernel.oversamplerLatencySamples() + (spectral ? spectralEQL.latencySamples() : 0);
    setLatencySamples (lat);
    lastLatency.store (lat);
}

void UrielAudioProcessor::releaseResources() { kernel.deInitialize(); }

bool UrielAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto in  = layouts.getMainInputChannelSet();
    const auto out = layouts.getMainOutputChannelSet();
    if (in != out) return false;
    if (in != juce::AudioChannelSet::mono() && in != juce::AudioChannelSet::stereo()) return false;

    // The optional sidechain (input bus 1) may be disabled, mono, or stereo.
    const auto sc = layouts.getChannelSet (true, 1);
    return sc.isDisabled() || sc == juce::AudioChannelSet::mono() || sc == juce::AudioChannelSet::stereo();
}

void UrielAudioProcessor::pushMacroParams()
{
    kernel.setParameter (UrielAUParameterAddress::mix,          apvts.getRawParameterValue ("mix")->load());
    kernel.setParameter (UrielAUParameterAddress::outputGainDB, apvts.getRawParameterValue ("output")->load());
    kernel.setParameter (UrielAUParameterAddress::clarity,      apvts.getRawParameterValue ("clarity")->load());
    kernel.setParameter (UrielAUParameterAddress::drive,        apvts.getRawParameterValue ("drive")->load());
    kernel.setParameter (UrielAUParameterAddress::resonance,    apvts.getRawParameterValue ("resonance")->load());
    kernel.setParameter (UrielAUParameterAddress::unmask,       apvts.getRawParameterValue ("unmask")->load());
    kernel.setParameter (UrielAUParameterAddress::resSharpness, apvts.getRawParameterValue ("resSharpness")->load());
    kernel.setParameter (UrielAUParameterAddress::autoGain,     apvts.getRawParameterValue ("autoGain")->load());
    kernel.setParameter (UrielAUParameterAddress::oversampling, apvts.getRawParameterValue ("oversampling")->load());
}

void UrielAudioProcessor::applyPendingBands()
{
    if (! bandsDirty.load (std::memory_order_acquire)) return;
    juce::SpinLock::ScopedTryLockType lock (bandLock);
    if (! lock.isLocked()) return;                       // message thread mid-edit; retry next block

    for (int i = 0; i < kMaxBands; ++i)
    {
        const auto& b = bands[(size_t) i];
        // A disabled band keeps its slot (node stays visible/editable) but is
        // fed to the kernel as inactive, so it processes no audio.
        kernel.setManualBand (i, b.active && b.enabled, b.freq, b.gainDb, b.q, b.type);
        kernel.setManualBandRouting (i, b.routing);
        kernel.setManualBandSlope (i, b.slope);
        // Spectral BEFORE dynamics: setManualBandDynamics's clear-guard reads the
        // spectral flag (a band is dynamic XOR spectral, sharing the offset path).
        kernel.setManualBandSpectral (i, b.spectral);
        kernel.setManualBandDynamics (i, b.dynamic, b.threshold, b.range, b.attackMs, b.releaseMs);
    }
    bandsDirty.store (false, std::memory_order_release);
}

void UrielAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    applyPendingBands();
    pushMacroParams();
    kernel.setSoloBand (soloBand.load (std::memory_order_relaxed));

    // Spectral mode: the linear-phase FFT engine renders the bands, so the
    // kernel's time-domain bands are switched off.
    const bool spectral = apvts.getRawParameterValue ("spectral")->load() > 0.5f;
    kernel.setManualBandsEnabled (! spectral);

    const bool bypassed = bypassParam != nullptr && bypassParam->get();
    kernel.setBypass (bypassed);

    const int numCh = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();
    if (numCh <= 0 || numSamples <= 0) return;

    // Sidechain input (bus 1), if the host has routed one.
    const float* scL = nullptr;
    const float* scR = nullptr;
    bool scStereo = false;
    float scPeak = 0.0f;
    if (getBusCount (true) > 1)
    {
        auto scBus = getBusBuffer (buffer, true, 1);
        if (scBus.getNumChannels() > 0)
        {
            scL = scBus.getReadPointer (0);
            scStereo = scBus.getNumChannels() > 1;
            scR = scStereo ? scBus.getReadPointer (1) : nullptr;
            for (int i = 0; i < numSamples; ++i)
            {
                scPeak = juce::jmax (scPeak, std::abs (scL[i]));
                if (scR != nullptr) scPeak = juce::jmax (scPeak, std::abs (scR[i]));
            }
        }
    }
    mScLevelDb.store (scPeak > 1.0e-6f ? juce::Decibels::gainToDecibels (scPeak) : -120.0f);

    float* L = buffer.getWritePointer (0);
    float* R = numCh > 1 ? buffer.getWritePointer (1) : nullptr;
    const bool stereo = (R != nullptr);

    // Record the dry input every block, so a bypassed block can play it back delayed by the reported latency.
    const int bypassLatency = kernel.oversamplerLatencySamples() + (spectral ? spectralEQL.latencySamples() : 0);
    const bool ringReady = bypassRing[0].size() == (size_t) kBypassRing;
    if (ringReady)
    {
        // Read while writing. A large offline block can span the entire ring.
        const bool delayDry = bypassed && bypassLatency > 0 && bypassLatency < kBypassRing;
        for (int i = 0; i < numSamples; ++i)
        {
            const size_t at = (size_t) ((bypassWrite + i) & (kBypassRing - 1));
            bypassRing[0][at] = L[i];
            bypassRing[1][at] = stereo ? R[i] : L[i];
            if (delayDry)
            {
                const size_t from = (at + kBypassRing - (size_t) bypassLatency) & (kBypassRing - 1);
                L[i] = bypassRing[0][from];
                if (stereo) R[i] = bypassRing[1][from];
            }
        }
        bypassWrite = (bypassWrite + numSamples) & (kBypassRing - 1);
    }

    // Spectral EQ renders the bands (linear phase) before the kernel's character
    // stages (drive/air/dynamics/unmask/resonance). When off it is fully bypassed.
    if (spectral && ! bypassed)
    {
        spectralEQL.process (L, numSamples);
        if (stereo) spectralEQR.process (R, numSamples);
    }

    kernel.process (L, stereo ? R : L, stereo, (AUAudioFrameCount) numSamples, scL, scR, scStereo);

    if (! bypassed)
    {
        mInPeakDb.store  ((float) juce::jmax (kernel.inputPeakLeftDB(),  kernel.inputPeakRightDB()));
        mOutPeakDb.store ((float) juce::jmax (kernel.outputPeakLeftDB(), kernel.outputPeakRightDB()));
        mLufs.store      ((float) kernel.outputLUFS());
    }

    const int lat = kernel.oversamplerLatencySamples() + (spectral ? spectralEQL.latencySamples() : 0);
    if (lat != lastLatency.exchange (lat)) setLatencySamples (lat);
}

// ---------------- manual bands (message thread) ----------------

void UrielAudioProcessor::setBand (int i, const Band& b)
{
    if (i < 0 || i >= kMaxBands) return;
    {
        juce::SpinLock::ScopedLockType lock (bandLock);
        bands[(size_t) i] = b;
    }
    bandsDirty.store (true, std::memory_order_release);
    if (apvts.getRawParameterValue ("spectral")->load() > 0.5f) refreshSpectralGains();
}

int UrielAudioProcessor::addBand (const Band& b)
{
    int slot = -1;
    {
        juce::SpinLock::ScopedLockType lock (bandLock);
        for (int i = 0; i < kMaxBands; ++i)
            if (! bands[(size_t) i].active) { slot = i; break; }
        if (slot >= 0) { bands[(size_t) slot] = b; bands[(size_t) slot].active = true; }
    }
    if (slot >= 0)
    {
        bandsDirty.store (true, std::memory_order_release);
        if (apvts.getRawParameterValue ("spectral")->load() > 0.5f) refreshSpectralGains();
    }
    return slot;
}

void UrielAudioProcessor::removeBand (int i)
{
    if (i < 0 || i >= kMaxBands) return;
    {
        juce::SpinLock::ScopedLockType lock (bandLock);
        bands[(size_t) i] = Band {};                     // inactive default
    }
    bandsDirty.store (true, std::memory_order_release);
    if (apvts.getRawParameterValue ("spectral")->load() > 0.5f) refreshSpectralGains();
}

int UrielAudioProcessor::activeBandCount() const
{
    int n = 0;
    for (const auto& b : bands) if (b.active) ++n;
    return n;
}

UrielAudioProcessor::MeterReadout UrielAudioProcessor::getMeters() const
{
    return { mInPeakDb.load(), mOutPeakDb.load(), mLufs.load() };
}

void UrielAudioProcessor::refreshSpectralGains()
{
    // Combined band response at log-spaced points -> interpolate to FFT bins ->
    // linear per-bin gains for the spectral engine. Message thread only.
    constexpr int nLog = 200;
    std::vector<double> logF ((size_t) nLog);
    for (int i = 0; i < nLog; ++i)
        logF[(size_t) i] = 20.0 * std::pow (1000.0, (double) i / (double) (nLog - 1));

    std::vector<float> sumDb ((size_t) nLog, 0.0f);
    std::vector<float> bandDb;
    {
        juce::SpinLock::ScopedLockType lock (bandLock);
        for (const auto& b : bands)
        {
            if (! b.active || ! b.enabled) continue;   // a switched-off band leaves the sound alone
            urielBandResponseDb (b.type, b.freq, b.gainDb, b.q, b.slope, currentSampleRate, logF, bandDb);
            for (int i = 0; i < nLog; ++i) sumDb[(size_t) i] += bandDb[(size_t) i];
        }
    }

    std::array<float, UrielSpectralEQ::numBins> gains;
    for (int k = 0; k < UrielSpectralEQ::numBins; ++k)
    {
        const double f = (double) k * currentSampleRate / (double) UrielSpectralEQ::fftSize;
        double db;
        if (f <= logF.front())      db = sumDb.front();
        else if (f >= logF.back())  db = sumDb.back();
        else
        {
            const double t = std::log (f / 20.0) / std::log (1000.0) * (double) (nLog - 1);
            const int i0 = juce::jlimit (0, nLog - 2, (int) t);
            const double frac = t - (double) i0;
            db = sumDb[(size_t) i0] + (float) frac * (sumDb[(size_t) (i0 + 1)] - sumDb[(size_t) i0]);
        }
        gains[(size_t) k] = (float) std::pow (10.0, db / 20.0);
    }
    spectralEQL.setGains (gains);
    spectralEQR.setGains (gains);
}

// ---------------- state ----------------

void UrielAudioProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    state.setProperty ("uiMode", uiMode.load(), nullptr);
    state.setProperty ("selectedBand", selectedBand.load(), nullptr);

    juce::ValueTree bandsTree ("bands");
    {
        juce::SpinLock::ScopedLockType lock (bandLock);
        for (int i = 0; i < kMaxBands; ++i)
        {
            const auto& b = bands[(size_t) i];
            if (! b.active) continue;
            juce::ValueTree n ("band");
            n.setProperty ("index", i, nullptr);
            n.setProperty ("enabled", b.enabled, nullptr);
            n.setProperty ("freq", b.freq, nullptr);
            n.setProperty ("gain", b.gainDb, nullptr);
            n.setProperty ("q", b.q, nullptr);
            n.setProperty ("type", b.type, nullptr);
            n.setProperty ("routing", b.routing, nullptr);
            n.setProperty ("slope", b.slope, nullptr);
            n.setProperty ("dynamic", b.dynamic, nullptr);
            n.setProperty ("spectral", b.spectral, nullptr);
            n.setProperty ("threshold", b.threshold, nullptr);
            n.setProperty ("range", b.range, nullptr);
            n.setProperty ("attackMs", b.attackMs, nullptr);
            n.setProperty ("releaseMs", b.releaseMs, nullptr);
            bandsTree.appendChild (n, nullptr);
        }
    }
    // setStateInformation hands the loaded tree (bands child included) to
    // apvts.replaceState, so copyState() can already carry a stale <bands>
    // from the last load. Strip every stale copy before appending the fresh
    // one, or each save/load cycle stacks another duplicate.
    for (auto stale = state.getChildWithName ("bands"); stale.isValid();
         stale = state.getChildWithName ("bands"))
        state.removeChild (stale, nullptr);

    state.appendChild (bandsTree, nullptr);

    if (auto xml = state.createXml())
        copyXmlToBinary (*xml, destData);
}

void UrielAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    auto xml = getXmlFromBinary (data, sizeInBytes);
    if (xml == nullptr) return;
    auto tree = juce::ValueTree::fromXml (*xml);
    if (! tree.isValid()) return;

    uiMode.store ((int) tree.getProperty ("uiMode", 0));
    selectedBand.store ((int) tree.getProperty ("selectedBand", -1));

    {
        juce::SpinLock::ScopedLockType lock (bandLock);
        bands.fill ({});
        // States saved before the duplicate-bands fix can carry several
        // <bands> children; the appended (freshest) one is always last.
        // Read the last match so already-bloated states heal on load.
        juce::ValueTree bandsTree;
        for (int c = tree.getNumChildren(); --c >= 0;)
            if (tree.getChild (c).hasType ("bands")) { bandsTree = tree.getChild (c); break; }
        for (int c = 0; c < bandsTree.getNumChildren(); ++c)
        {
            auto n = bandsTree.getChild (c);
            const int i = (int) n.getProperty ("index", -1);
            if (i < 0 || i >= kMaxBands) continue;
            Band b;
            b.active  = true;
            b.enabled = (bool) n.getProperty ("enabled", true);   // old projects: all enabled
            b.freq    = (float) (double) n.getProperty ("freq", 1000.0);
            b.gainDb  = (float) (double) n.getProperty ("gain", 0.0);
            b.q       = (float) (double) n.getProperty ("q", 1.0);
            b.type    = (int) n.getProperty ("type", (int) UrielFilterType::bell);
            b.routing = (int) n.getProperty ("routing", (int) UrielBandRouting::stereo);
            b.slope   = (int) n.getProperty ("slope", (int) UrielFilterSlope::db12);
            b.dynamic   = (bool) n.getProperty ("dynamic", false);
            b.spectral  = (bool) n.getProperty ("spectral", false);
            b.threshold = (float) (double) n.getProperty ("threshold", -24.0);
            b.range     = (float) (double) n.getProperty ("range", 0.0);
            b.attackMs  = (float) (double) n.getProperty ("attackMs", 12.0);
            b.releaseMs = (float) (double) n.getProperty ("releaseMs", 120.0);
            bands[(size_t) i] = b;
        }
    }
    bandsDirty.store (true, std::memory_order_release);

    apvts.replaceState (tree);
}

// ---------------- factory presets ----------------

juce::StringArray UrielAudioProcessor::getFactoryPresetNames()
{
    return { "Init (Flat)", "Vocal Air", "Warm Master", "Bright & Open", "Surgical Clean", "Lo-Fi Tape" };
}

void UrielAudioProcessor::loadFactoryPreset (int index)
{
    for (int i = 0; i < kMaxBands; ++i) removeBand (i);
    setSelectedBand (-1);
    setSoloBand (-1);

    const auto setP = [this] (const char* id, float v)
    {
        if (auto* p = apvts.getParameter (id)) p->setValueNotifyingHost (p->convertTo0to1 (v));
    };
    // reset all macros to defaults
    setP ("mix", 100.0f); setP ("output", 0.0f); setP ("clarity", 100.0f); setP ("drive", 0.0f);
    setP ("resonance", 0.0f); setP ("unmask", 0.0f); setP ("resSharpness", 50.0f);
    setP ("oversampling", 4.0f); setP ("autoGain", 0.0f); setP ("spectral", 0.0f);

    using T = UrielFilterType;
    using S = UrielFilterSlope;
    switch (index)
    {
        case 1: // Vocal Air
            addBand ({ true, 90.0f,    0.0f, 0.707f, (int) T::lowCut,   0, (int) S::db24 });
            addBand ({ true, 300.0f,  -2.0f, 1.2f,   (int) T::bell,     0, 0 });
            addBand ({ true, 5000.0f,  2.0f, 1.0f,   (int) T::bell,     0, 0 });
            addBand ({ true, 11000.0f, 3.5f, 0.7f,   (int) T::highShelf,0, 0 });
            setP ("resonance", 25.0f);
            break;
        case 2: // Warm Master
            addBand ({ true, 110.0f,   1.5f, 0.7f, (int) T::lowShelf, 0, 0 });
            addBand ({ true, 450.0f,   1.0f, 0.8f, (int) T::bell,     0, 0 });
            addBand ({ true, 3200.0f, -1.5f, 1.0f, (int) T::bell,     0, 0 });
            addBand ({ true, 19000.0f, 0.0f, 0.707f,(int) T::highCut, 0, (int) S::db12 });
            setP ("drive", 12.0f); setP ("clarity", 60.0f);
            break;
        case 3: // Bright & Open
            addBand ({ true, 220.0f,  -1.5f, 1.0f, (int) T::bell,      0, 0 });
            addBand ({ true, 8000.0f,  3.0f, 0.7f, (int) T::highShelf, 0, 0 });
            addBand ({ true, 13000.0f, 2.0f, 0.8f, (int) T::bell,      0, 0 });
            setP ("clarity", 100.0f);
            break;
        case 4: // Surgical Clean (dynamic resonance does the work)
            setP ("resonance", 65.0f); setP ("resSharpness", 75.0f);
            break;
        case 5: // Lo-Fi Tape
            addBand ({ true, 130.0f,   0.0f, 0.707f, (int) T::lowCut,  0, (int) S::db12 });
            addBand ({ true, 1000.0f,  2.0f, 0.9f,   (int) T::bell,    0, 0 });
            addBand ({ true, 7500.0f,  0.0f, 0.707f, (int) T::highCut, 0, (int) S::db24 });
            setP ("drive", 40.0f); setP ("clarity", 30.0f);
            break;
        default: break;   // Init (Flat) = nothing
    }

    if (apvts.getRawParameterValue ("spectral")->load() > 0.5f) refreshSpectralGains();
}

juce::AudioProcessorEditor* UrielAudioProcessor::createEditor()
{
    return new UrielAudioProcessorEditor (*this);
}

// This creates new instances of the plugin.
#ifndef WOLFSYNTH_EMBEDS_URIEL
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new UrielAudioProcessor();
}
#endif
