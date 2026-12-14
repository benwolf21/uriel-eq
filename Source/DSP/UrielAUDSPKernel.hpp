//
//  UrielAUDSPKernel.hpp
//  UrielAU
//
//  Created by Wolf on 7/14/26.
//
//  Phase A: a real topology-preserving-transform (TPT) state-variable
//  filter engine for the manual EQ bands — the zero-delay-feedback
//  structure from Zavalishin's virtual-analog filter design work, which
//  behaves correctly under live parameter movement (no coefficient-update
//  glitches) and stays stable arbitrarily close to Nyquist. One SVF core
//  produces all 7 band types (Bell, Low/High Shelf, Low/High Cut, Notch,
//  Band-pass) via different linear combinations of its low/band/high taps
//  — see makeSVFCoeffs / processSVF below for the derivation.
//
//  Frequency is smoothed in log space, gain in dB — both per the standard
//  "smooth in the perceptual domain" rule, so a drag from 100->200 Hz reads
//  the same as 5k->10k, and gain changes don't zipper.
//
//  Phase 2: analysis is no longer 24 fixed bandpass+envelope taps computed
//  inline every sample. The render thread now just writes raw pre/post
//  samples into lock-free ring buffers (real-time safe, O(1) per sample);
//  a proper windowed FFT runs on the UI/analysis side (UrielSpectrumAnalyzer.swift,
//  via Accelerate/vDSP), fully off the real-time path.
//
//  Phase 3: an optional 4x-oversampled asymmetric-tanh saturation stage
//  (Drive) sits after the manual bands and before the permanent air
//  circuit — shape the tone first, then add harmonic character, then the
//  final high-frequency sweetening. See UrielOversampler.hpp for the
//  oversampling design and the numeric verification behind it.

#pragma once

#include "UrielTypes.h"
#include <algorithm>
#include <array>
#include <cmath>

#include "UrielParameterAddresses.h"
#include "UrielRingBuffer.hpp"
#include "UrielOversampler.hpp"
#include "UrielMeters.hpp"

static const int kUrielAUMaxManualBands = 24;

// Permanent air circuit constants — file scope (not private to the kernel
// class) specifically so the UI's preview-curve renderer can simulate the
// exact same circuit instead of guessing at or duplicating these numbers.
// kUrielAirMix is the *maximum* mix at 100% Clarity — the actual amount
// used is Clarity-scaled (see mAirMixTarget), Clarity defaults to 100% so
// existing behavior is unchanged unless the user touches the new control.
static constexpr double kUrielAirFreq = 11000.0;
static constexpr double kUrielAirQ = 0.7;
static constexpr double kUrielAirInternalGainDB = 6.0;
static constexpr double kUrielAirMix = 0.5; // net effect at 100% Clarity: ~+3.5 dB broad lift above ~8-10 kHz

// Per-band Spectral Dynamics tuning (see mManualSpectral). The shoulders sit
// ±kSpecNeighborRatio (≈0.85 oct) either side of the centre; kSpecPromMarginDB
// is the peak-prominence (narrow-centre vs. shoulder-average, in dB) that must
// be exceeded before any cut — measured/calibrated so a flat broadband signal
// reads below it and an isolated resonance reads well above it.
static constexpr double kSpecNeighborRatio = 2.3;
static constexpr double kSpecShoulderQ     = 1.4;
static constexpr double kSpecRatio         = 2.0;   // cut per dB of prominence past the margin
// Calibrated via FunctionalTest: an isolated 1 kHz resonance measures ~9 dB of
// narrow-vs-shoulder prominence, three equal tones 0.5 oct apart only ~3.7 dB.
// A 5 dB margin cleanly clears the second (no cut) while the first still cuts.
static constexpr double kSpecPromMarginDB  = 5.0;

enum class UrielFilterType : int {
    bell = 0,
    lowShelf = 1,
    highShelf = 2,
    lowCut = 3,
    highCut = 4,
    notch = 5,
    bandPass = 6
};

// Phase 4: which part of the stereo image a manual band actually touches.
// stereo (default) matches all prior behavior exactly — both channels,
// independently. left/right isolate one channel and leave the other
// completely untouched. mid/side transform to Mid=(L+R)/2, Side=(L-R)/2
// around just that band's own processing step, filter only the selected
// one, then fold back (L'=Mid'+Side, R'=Mid'-Side or L'=Mid+Side',
// R'=Mid-Side') — an exact, lossless transform, not an approximation.
enum class UrielBandRouting : int {
    stereo = 0,
    left = 1,
    right = 2,
    mid = 3,
    side = 4
};

// Phase 10 (v2 roadmap): adjustable Low Cut/High Cut slope. db12 is 0 —
// not just an arbitrary choice, but so a zero-initialized array (an old
// saved project with no "slope" key at all) reproduces today's single-
// stage behavior exactly, the same backward-compatibility trick already
// used for UrielBandRouting::stereo. Every other manual band type (Bell,
// Shelf, Notch, Band-pass) ignores this entirely and always runs a single
// stage, same as before this phase.
enum class UrielFilterSlope : int {
    db12 = 0,
    db6 = 1,
    db24 = 2,
    db36 = 3,
    db48 = 4,
    db72 = 5,
    db96 = 6   // "brickwall" — 8 cascaded 2nd-order Butterworth sections
};

static constexpr int kUrielMaxSlopeStages = 8;

// MARK: - TPT state-variable filter (the real EQ engine)

struct UrielSVFCoeffs {
    double k = 1.0;
    double a1 = 1.0, a2 = 0.0, a3 = 0.0;
    double A = 1.0; // linear gain (10^(dB/20)) — only meaningful for bell/shelf types
    UrielFilterType type = UrielFilterType::bell;
};

struct UrielSVFState {
    double ic1eq = 0.0, ic2eq = 0.0;
    inline void reset() { ic1eq = 0.0; ic2eq = 0.0; }
};

static inline double urielFlushDenormal(double x) {
    return (std::fabs(x) < 1e-30) ? 0.0 : x;
}

// Zero-delay-feedback SVF core + per-type output tap. Bell/shelf derivations:
// the SVF's bandpass tap (v1) has unity gain exactly at the center frequency
// regardless of Q (a property of the continuous prototype this structure
// mirrors), so `input + (A-1)*v1` gives A at center and 1 (0 dB) away from
// it — a bell, with no separate gain-folding into k needed. Low/high shelf
// use the same trick against the lowpass/highpass taps, which are 1/0 and
// 0/1 at DC/Nyquist respectively.
static inline double processSVF(double input, UrielSVFState &s, const UrielSVFCoeffs &c) {
    double v3 = input - s.ic2eq;
    double v1 = c.a1 * s.ic1eq + c.a2 * v3;
    double v2 = s.ic2eq + c.a2 * s.ic1eq + c.a3 * v3;
    s.ic1eq = urielFlushDenormal(2.0 * v1 - s.ic1eq);
    s.ic2eq = urielFlushDenormal(2.0 * v2 - s.ic2eq);

    switch (c.type) {
        case UrielFilterType::lowCut:   return input - c.k * v1 - v2;         // highpass tap
        case UrielFilterType::highCut:  return v2;                            // lowpass tap
        // v1 alone scales with Q (it's the constant-*Q* bandpass tap, not
        // constant-peak) — k*v1 is the unity-peak-at-center tap, confirmed by
        // the notch formula below already using exactly this (input - k*v1
        // nulling perfectly at center in the measurement harness).
        case UrielFilterType::bandPass: return c.k * v1;
        case UrielFilterType::notch:    return input - c.k * v1;
        case UrielFilterType::bell:     return input + (c.A - 1.0) * c.k * v1;
        case UrielFilterType::lowShelf: return input + (c.A - 1.0) * v2;
        case UrielFilterType::highShelf:{
            double hp = input - c.k * v1 - v2;
            return input + (c.A - 1.0) * hp;
        }
    }
    return input;
}

static UrielSVFCoeffs makeSVFCoeffs(UrielFilterType type, double freq, double q, double gainDB, double sampleRate) {
    double safeFreq = std::clamp(freq, 5.0, 0.45 * sampleRate);
    double g = std::tan(M_PI * safeFreq / sampleRate);
    double safeQ = std::max(q, 0.05);

    double k;
    if (type == UrielFilterType::bell) {
        // Andy Simper's SVF cookbook bell design: folding sqrt(linear gain)
        // into k (rather than a plain 1/Q shared by every filter type) is
        // what keeps the -3dB-relative-to-peak bandwidth the same whether
        // boosting or cutting the same amount at the same Q. Without it
        // (this project's original formula, a bare k=1/Q below), the tap
        // formula's (A-1)*k*v1 still hits the exact target dB at center —
        // which is why the existing bellGainIsQIndependent/
        // bellCutMatchesBoostMagnitude tests passed — but the *shape*
        // around center is badly asymmetric: since dB is logarithmic and
        // linear gain approaches 0 for a deep cut, even v1 values well
        // short of its own peak already read as enormous dB drops, so cuts
        // visually collapse into a narrow spike while boosts of the same
        // magnitude spread wide. Measured directly: at Q=1, ±6dB, the old
        // formula gave a 1.84-octave boost vs. a 1.01-octave cut (1.8x
        // asymmetric) — confirmed via UrielDSPRegressionTests
        // (bellBandwidthSymmetricAcrossBoostAndCut), which now also
        // confirms this fix actually closes that gap, not just assumed from
        // the reference formula.
        double bellA = std::pow(10.0, gainDB / 40.0); // sqrt(linear gain)
        k = 1.0 / (safeQ * bellA);
    } else {
        k = 1.0 / safeQ;
    }

    double a1 = 1.0 / (1.0 + g * (g + k));
    double a2 = g * a1;
    double a3 = g * a2;

    UrielSVFCoeffs c;
    c.k = k; c.a1 = a1; c.a2 = a2; c.a3 = a3;
    c.type = type;
    c.A = std::pow(10.0, gainDB / 20.0);
    return c;
}

// MARK: - One-pole TPT filter (Phase 10's 6dB/oct Low/High Cut option)
//
// A single real pole has no Q/resonance concept at all, so this is a
// separate, simpler structure from the SVF above rather than the SVF with
// some stage count of "0.5" — same zero-delay-feedback/trapezoidal-
// integration lineage (Zavalishin's one-pole TPT filter), so it shares the
// SVF's good behavior under live coefficient changes (no zipper noise).
// Lowpass and highpass are complementary by construction (hp = input - lp),
// which is what makes this exactly correct for both Low Cut (highpass) and
// High Cut (lowpass) — verified against the mathematically-guaranteed
// -3dB-at-cutoff point and a measured 6dB/octave asymptotic rolloff in
// UrielSlopeTests, not just assumed from the derivation.
struct UrielOnePoleCoeffs {
    double a = 1.0;
};

struct UrielOnePoleState {
    double s = 0.0;
    inline void reset() { s = 0.0; }
};

static UrielOnePoleCoeffs makeOnePoleCoeffs(double freq, double sampleRate) {
    double safeFreq = std::clamp(freq, 5.0, 0.45 * sampleRate);
    double g = std::tan(M_PI * safeFreq / sampleRate);
    UrielOnePoleCoeffs c;
    c.a = g / (1.0 + g);
    return c;
}

static inline double processOnePoleLowpass(double input, UrielOnePoleState &s, const UrielOnePoleCoeffs &c) {
    double v = (input - s.s) * c.a;
    double lp = v + s.s;
    s.s = urielFlushDenormal(lp + v);
    return lp;
}

static inline double processOnePoleHighpass(double input, UrielOnePoleState &s, const UrielOnePoleCoeffs &c) {
    return input - processOnePoleLowpass(input, s, c);
}

// MARK: - Adjustable slope (Low Cut/High Cut only) — shared math
//
// These are plain free functions, not kernel methods, specifically so the
// UI's preview-curve simulation (UrielSpectrumRenderer.simulateChainResponseDB,
// reachable via the same bridging header) can call the exact same formulas
// the real-time kernel uses, rather than a hand-re-derived copy that could
// silently drift from what's actually heard — precisely the failure mode
// Phase 1's transfer-function rewrite already fixed once for the base SVF
// math.
static inline bool urielIsOnePoleSlope(UrielFilterSlope slope) {
    return slope == UrielFilterSlope::db6;
}

// Number of cascaded 2nd-order SVF stages for a given slope — meaningless
// (and never consulted) for db6, which takes the one-pole path instead.
static inline int urielSlopeStageCount(UrielFilterSlope slope) {
    switch (slope) {
        case UrielFilterSlope::db24: return 2;
        case UrielFilterSlope::db36: return 3;
        case UrielFilterSlope::db48: return 4;
        case UrielFilterSlope::db72: return 6;
        case UrielFilterSlope::db96: return 8;
        case UrielFilterSlope::db12:
        case UrielFilterSlope::db6:
        default: return 1;
    }
}

// The standard Butterworth cascaded-biquad pole-Q table, derived directly
// from pole placement rather than pulled from a hardcoded (and possibly
// mistyped) lookup table: for a Butterworth filter of order n=2*totalStages
// built as totalStages cascaded 2nd-order sections, 0-based section
// `stageIndex` has Q = 1/(2*cos(phi)), phi = (2*(stageIndex+1)-1)*pi/(2n).
// Scaled by (userQ/0.70710678...) so that totalStages=1 reduces to exactly
// userQ (phi=45 degrees, butterworthQ=1/sqrt(2), so the scale factor
// cancels perfectly) — confirmed numerically in UrielSlopeTests, not just
// algebraically — which keeps today's single-stage 12dB/oct behavior
// byte-for-byte unchanged, and keeps the user's own Q knob a meaningful
// "how resonant" control at every slope instead of a dead knob once
// cascading kicks in (Q=0.7071, the default for a fresh cut node, gives an
// exact, textbook-flat Butterworth response at every slope).
static inline double urielButterworthStageQ(int stageIndex, int totalStages, double userQ) {
    int n = 2 * std::max(totalStages, 1);
    double phi = (2.0 * double(stageIndex + 1) - 1.0) * M_PI / (2.0 * double(n));
    double butterworthQ = 1.0 / (2.0 * std::cos(phi));
    return butterworthQ * (userQ / 0.70710678118654752440);
}

// Included here, not from the top like UrielRingBuffer.hpp/UrielOversampler.hpp
// — it uses UrielFilterType/UrielSVFCoeffs/UrielSVFState/makeSVFCoeffs/
// processSVF, all defined just above, and needs them already visible.
#include "UrielAutoResonance.hpp"
#include "UrielUnmask.hpp"

class UrielAUDSPKernel {
public:
    void initialize(double sampleRate) {
        mSampleRate = sampleRate;

        // Permanent, always-on "air" shelf — fixed coefficients computed once,
        // never touched by the parameter/UI layer except for its overall mix
        // amount (Clarity). Broad and gentle (low Q, no resonant bump) so it
        // reads as open and sparkly rather than a harsh peak, closer to how a
        // parallel high-frequency EQ like Clariphonic opens up the top end.
        mAirCoeffs = makeSVFCoeffs(UrielFilterType::highShelf, kUrielAirFreq, kUrielAirQ, kUrielAirInternalGainDB, mSampleRate);

        mSaturatorLeft.initialize(mOversamplingStages);
        mSaturatorRight.initialize(mOversamplingStages);
        // Explicit, rather than relying on UrielDelayLine's own default
        // member length matching mOversamplingStages' default — two
        // independent defaults staying in sync by coincidence is exactly
        // the kind of thing that quietly stops being true after a later
        // edit to either one.
        mDryDelayLeft.setLength(mSaturatorLeft.latencySamples());
        mDryDelayRight.setLength(mSaturatorRight.latencySamples());
        mAutoResonance.initialize(sampleRate);
        mUnmask.initialize(sampleRate);
        mInputPeakLeft.initialize(sampleRate);
        mInputPeakRight.initialize(sampleRate);
        mOutputPeakLeft.initialize(sampleRate);
        mOutputPeakRight.initialize(sampleRate);
        mOutputLoudness.initialize(sampleRate);

        reset();
    }

    void deInitialize() {}

    void reset() {
        mPreRingBuffer.reset();
        mPostRingBuffer.reset();
        for (int i = 0; i < kUrielAUMaxManualBands; ++i) {
            for (auto &s : mManualLeftState[i]) s.reset();
            for (auto &s : mManualRightState[i]) s.reset();
            mManualOnePoleLeftState[i].reset();
            mManualOnePoleRightState[i].reset();
            mManualDetState[i].reset();
            mManualDynEnv[i] = 0.0;
            mManualDynOffsetDB[i] = 0.0;
            mManualSpecCenterState[i].reset();
            mManualSpecLoState[i].reset();
            mManualSpecHiState[i].reset();
            mManualSpecEnvC[i] = 0.0;
            mManualSpecEnvLo[i] = 0.0;
            mManualSpecEnvHi[i] = 0.0;
        }
        mAirLeftState.reset();
        mAirRightState.reset();
        mSaturatorLeft.reset();
        mSaturatorRight.reset();
        mDryDelayLeft.reset();
        mDryDelayRight.reset();
        mAutoResonance.reset();
        mUnmask.reset();
        mInputPeakLeft.reset();
        mInputPeakRight.reset();
        mOutputPeakLeft.reset();
        mOutputPeakRight.reset();
        mOutputLoudness.reset();
        mMixSmoothed = mMixTarget;
        mOutputGainDBSmoothed = mOutputGainDBTarget;
        mAirMixSmoothed = mAirMixTarget;
        mDriveSmoothed = mDriveTarget;
        mResonanceSmoothed = mResonanceTarget;
        mUnmaskSmoothed = mUnmaskTarget;
        mResSharpnessSmoothed = mResSharpnessTarget;
        mDryMS = 0.0;
        mWetMS = 0.0;
        mSoloStateLeft.reset();
        mSoloStateRight.reset();
    }

    AUAudioFrameCount maximumFramesToRender() const { return mMaxFrames; }
    void setMaximumFramesToRender(AUAudioFrameCount frames) { mMaxFrames = frames; }

    bool isBypassed() const { return mBypassed; }
    void setBypass(bool bypassed) { mBypassed = bypassed; }

    void setParameter(AUParameterAddress address, AUValue value) {
        switch (address) {
            case UrielAUParameterAddress::mix: mMixTarget = value / 100.0; break;
            case UrielAUParameterAddress::outputGainDB: mOutputGainDBTarget = double(value); break;
            case UrielAUParameterAddress::clarity: mAirMixTarget = (value / 100.0) * kUrielAirMix; break;
            case UrielAUParameterAddress::drive: mDriveTarget = double(value); break;
            case UrielAUParameterAddress::resonance: mResonanceTarget = double(value); break;
            case UrielAUParameterAddress::unmask: mUnmaskTarget = double(value); break;
            case UrielAUParameterAddress::resSharpness: mResSharpnessTarget = double(value); break;
            case UrielAUParameterAddress::autoGain: mAutoGain = value > 0.5f; break;
            case UrielAUParameterAddress::oversampling: {
                int stages = std::clamp(int(std::lround(double(value))), 0, kUrielOversamplerMaxStages);
                if (stages != mOversamplingStages) {
                    mOversamplingStages = stages;
                    // A depth change is a rare, deliberate settings choice,
                    // not something continuously automated like Drive/Mix —
                    // setStages() resets the saturator's own internal state
                    // (see UrielOversampledSaturator's own comment on why),
                    // and the kernel's separate dry-path delay lines must be
                    // re-matched to the new real latency at the same time,
                    // or the Mix blend below would combine a wet path at the
                    // new latency against a dry path still delayed by the
                    // old one — a real, audible comb filter, not just a click.
                    mSaturatorLeft.setStages(mOversamplingStages);
                    mSaturatorRight.setStages(mOversamplingStages);
                    int latency = mSaturatorLeft.latencySamples();
                    mDryDelayLeft.setLength(latency);
                    mDryDelayRight.setLength(latency);
                }
                break;
            }
            default: break;
        }
    }

    AUValue getParameter(AUParameterAddress address) const {
        switch (address) {
            case UrielAUParameterAddress::mix: return mMixTarget * 100.0;
            case UrielAUParameterAddress::outputGainDB: return mOutputGainDBTarget;
            case UrielAUParameterAddress::drive: return mDriveTarget;
            case UrielAUParameterAddress::clarity: return (mAirMixTarget / kUrielAirMix) * 100.0;
            case UrielAUParameterAddress::resonance: return mResonanceTarget;
            case UrielAUParameterAddress::unmask: return mUnmaskTarget;
            case UrielAUParameterAddress::resSharpness: return mResSharpnessTarget;
            case UrielAUParameterAddress::autoGain: return mAutoGain ? 1.0f : 0.0f;
            case UrielAUParameterAddress::oversampling: return AUValue(mOversamplingStages);
            default: return 0;
        }
    }

    // For the UI's live "what is it doing right now" indicator — per the
    // roadmap's own requirement that this never be invisible processing.
    int autoResonanceNumBands() const { return mAutoResonance.numBands(); }
    double autoResonanceBandFreq(int band) const { return mAutoResonance.bandFrequency(band); }
    double autoResonanceBandReductionDB(int band) const { return mAutoResonance.currentReductionDB(band); }
    double autoResonanceFastEnvelope(int band) const { return mAutoResonance.currentFastEnvelope(band); }
    double autoResonanceSlowEnvelope(int band) const { return mAutoResonance.currentSlowEnvelope(band); }

    // Cross-track unmask indicators (live per-band ducking) for the UI overlay.
    int unmaskNumBands() const { return mUnmask.numBands(); }
    double unmaskBandFreq(int band) const { return mUnmask.bandFrequency(band); }
    double unmaskBandReductionDB(int band) const { return mUnmask.bandReductionDB(band); }

    // Metering (v2 roadmap Phase 9). Input taps the true, unprocessed
    // signal; output taps the final processed signal, right before it's
    // written out. Headroom is just 0 - inputPeakDB, computed on the Swift
    // side rather than duplicated here.
    double inputPeakLeftDB() const { return mInputPeakLeft.peakDB(); }
    double inputPeakRightDB() const { return mInputPeakRight.peakDB(); }
    double outputPeakLeftDB() const { return mOutputPeakLeft.peakDB(); }
    double outputPeakRightDB() const { return mOutputPeakRight.peakDB(); }
    double outputLUFS() const { return mOutputLoudness.currentLUFS(); }

    // Read-only raw sample capture — real-time safe to write (audio thread),
    // safe to read from any other thread at any time. "Pre" is the untouched
    // input, "Post" is the final processed output; the analysis layer runs
    // a real FFT on whatever it reads here, entirely off the audio thread.
    size_t readPreSamples(float *dest, size_t count) const { return mPreRingBuffer.readLatest(dest, count); }
    size_t readPostSamples(float *dest, size_t count) const { return mPostRingBuffer.readLatest(dest, count); }

    // Fixed regardless of the DRIVE setting (the saturator's matched-delay
    // bypass path means this many samples of latency are always present,
    // engaged or not, so the host's PDC alignment never has to move under a
    // live mix just because Drive got automated across zero) — but NOT
    // fixed regardless of the OVERSAMPLING DEPTH setting (Phase 11), which
    // genuinely does change real latency by design (Off removes it
    // entirely; higher depths add more). AUAudioUnit.latency reads this
    // live, so a host that re-queries it after the user changes depth gets
    // the correct new value — though AUv3's live-latency-change notification
    // support genuinely varies by host, a real constraint of the framework
    // itself, not something this plugin can paper over.
    int oversamplerLatencySamples() const { return mSaturatorLeft.latencySamples(); }

    // MARK: - Manual bands (user-placed nodes)

    void setManualBand(int index, bool active, double freq, double gainDB, double q, int typeRaw) {
        if (index < 0 || index >= kUrielAUMaxManualBands) return;
        bool wasInactive = !mManualActive[index];
        mManualActive[index] = active;
        mManualType[index] = static_cast<UrielFilterType>(std::clamp(typeRaw, 0, 6));
        mManualFreqTarget[index] = std::clamp(freq, 20.0, 20000.0);
        // -96 dB is ~63,000x quieter than the original — for any real program
        // material this is indistinguishable from actually muting that band.
        mManualGainTarget[index] = std::clamp(gainDB, -96.0, 24.0);
        mManualQTarget[index] = std::clamp(q, 0.1, 10.0);
        // Snap on first placement so a fresh node doesn't sweep in from freq 0;
        // subsequent drags of an already-active node still glide smoothly.
        if (active && wasInactive) {
            mManualLogFreqSmoothed[index] = std::log(mManualFreqTarget[index]);
            mManualGainSmoothed[index] = mManualGainTarget[index];
            mManualQSmoothed[index] = mManualQTarget[index];
            for (auto &s : mManualLeftState[index]) s.reset();
            for (auto &s : mManualRightState[index]) s.reset();
            mManualOnePoleLeftState[index].reset();
            mManualOnePoleRightState[index].reset();
        }
    }

    bool manualBandActive(int index) const {
        return index >= 0 && index < kUrielAUMaxManualBands ? mManualActive[index] : false;
    }
    double manualBandFreq(int index) const {
        return index >= 0 && index < kUrielAUMaxManualBands ? mManualFreqTarget[index] : 0.0;
    }
    double manualBandGain(int index) const {
        return index >= 0 && index < kUrielAUMaxManualBands ? mManualGainTarget[index] : 0.0;
    }
    double manualBandQ(int index) const {
        return index >= 0 && index < kUrielAUMaxManualBands ? mManualQTarget[index] : 1.0;
    }
    int manualBandType(int index) const {
        return index >= 0 && index < kUrielAUMaxManualBands ? static_cast<int>(mManualType[index]) : 0;
    }
    int maxManualBands() const { return kUrielAUMaxManualBands; }

    // Separate setter (not folded into setManualBand's existing signature)
    // specifically to avoid any risk around C++ default-argument import
    // reliability across Swift versions — every existing setManualBand call
    // site keeps working unchanged, and routing is opt-in.
    void setManualBandRouting(int index, int routingRaw) {
        if (index < 0 || index >= kUrielAUMaxManualBands) return;
        mManualRouting[index] = static_cast<UrielBandRouting>(std::clamp(routingRaw, 0, 4));
    }
    int manualBandRouting(int index) const {
        return index >= 0 && index < kUrielAUMaxManualBands ? static_cast<int>(mManualRouting[index]) : 0;
    }

    // Phase 10: adjustable Low Cut/High Cut slope. A separate setter, same
    // reasoning as setManualBandRouting above — keeps setManualBand's
    // existing signature/call sites untouched and avoids any C++-default-
    // argument Swift-import risk.
    void setManualBandSlope(int index, int slopeRaw) {
        if (index < 0 || index >= kUrielAUMaxManualBands) return;
        mManualSlope[index] = static_cast<UrielFilterSlope>(std::clamp(slopeRaw, 0, 6));
    }
    int manualBandSlope(int index) const {
        return index >= 0 && index < kUrielAUMaxManualBands ? static_cast<int>(mManualSlope[index]) : 0;
    }

    // Per-band Dynamic EQ (Pro-Q-style). When enabled, the band's gain moves
    // from its static value toward static+range as the energy in the band's own
    // frequency region (a bandpass detector at the band's freq/Q) crosses
    // threshold — negative range = compress/duck when loud (de-ess, tame
    // resonance), positive range = expand/lift when loud. Built on the exact
    // per-band envelope-follower + per-block coefficient-bake pattern the
    // Auto-Resonance bank already uses, so a band at range 0 (default) is a
    // mathematically exact no-op. Detection is feed-forward from the raw input
    // (no gain-change feedback loop), so it stays unconditionally stable.
    void setManualBandDynamics(int index, bool dynamic, double thresholdDB, double rangeDB, double attackMs, double releaseMs) {
        if (index < 0 || index >= kUrielAUMaxManualBands) return;
        mManualDynamic[index] = dynamic;
        mManualDynThresholdDB[index] = std::clamp(thresholdDB, -90.0, 0.0);
        mManualDynRangeDB[index] = std::clamp(rangeDB, -30.0, 30.0);
        mManualDynAttackMs[index] = std::clamp(attackMs, 0.1, 500.0);
        mManualDynReleaseMs[index] = std::clamp(releaseMs, 1.0, 2000.0);
        // Only clear the shared offset if the band isn't spectral either — a
        // spectral band drives this same offset, and applyPendingBands re-pushes
        // dynamics on every edit (see setManualBandSpectral's ordering note).
        if (!dynamic && !mManualSpectral[index]) { mManualDynOffsetDB[index] = 0.0; mManualDynEnv[index] = 0.0; }
    }

    // Per-band Spectral Dynamics ("Make Spectral"). A spectral band and a dynamic
    // band are mutually exclusive modes that share threshold/range/attack/release
    // and the applied-offset path. Separate setter, same Swift-import reasoning as
    // setManualBandRouting/Slope. IMPORTANT: applyPendingBands must call this
    // BEFORE setManualBandDynamics so that setter's clear-guard sees the right
    // spectral flag.
    void setManualBandSpectral(int index, bool spectral) {
        if (index < 0 || index >= kUrielAUMaxManualBands) return;
        const bool wasOff = !mManualSpectral[index];
        mManualSpectral[index] = spectral;
        if (spectral && wasOff) {                          // fresh enable: start clean
            mManualSpecCenterState[index].reset();
            mManualSpecLoState[index].reset();
            mManualSpecHiState[index].reset();
            mManualSpecEnvC[index] = 0.0;
            mManualSpecEnvLo[index] = 0.0;
            mManualSpecEnvHi[index] = 0.0;
        }
        if (!spectral && !mManualDynamic[index]) { mManualDynOffsetDB[index] = 0.0; }
    }
    bool manualBandSpectral(int index) const {
        return index >= 0 && index < kUrielAUMaxManualBands ? mManualSpectral[index] : false;
    }
    bool manualBandDynamic(int index) const {
        return index >= 0 && index < kUrielAUMaxManualBands ? mManualDynamic[index] : false;
    }
    double manualBandDynThreshold(int index) const {
        return index >= 0 && index < kUrielAUMaxManualBands ? mManualDynThresholdDB[index] : 0.0;
    }
    double manualBandDynRange(int index) const {
        return index >= 0 && index < kUrielAUMaxManualBands ? mManualDynRangeDB[index] : 0.0;
    }
    double manualBandDynAttack(int index) const {
        return index >= 0 && index < kUrielAUMaxManualBands ? mManualDynAttackMs[index] : 10.0;
    }
    double manualBandDynRelease(int index) const {
        return index >= 0 && index < kUrielAUMaxManualBands ? mManualDynReleaseMs[index] : 120.0;
    }
    // Live applied dynamic gain offset (dB) for the UI's breathing-band overlay.
    double manualBandDynOffsetDB(int index) const {
        return index >= 0 && index < kUrielAUMaxManualBands ? mManualDynOffsetDB[index] : 0.0;
    }

    // Per-band solo/listen (transient UI state, not persisted). -1 = off.
    void setSoloBand(int index) { mSoloBand = index; }
    int soloBand() const { return mSoloBand; }

    // When false, the time-domain manual bands are skipped — the JUCE wrapper's
    // linear-phase spectral EQ renders them instead (Spectral mode).
    void setManualBandsEnabled(bool enabled) { mManualBandsEnabled = enabled; }

    // Processes one render block in place. Pass the same pointer for left/right
    // (with stereo=false) to process mono. scL/scR are the optional sidechain
    // input for the Unmask processor (nullptr = no sidechain, unmask inert).
    void process(float *left, float *right, bool stereo, AUAudioFrameCount frameCount,
                 const float *scL = nullptr, const float *scR = nullptr, bool scStereo = false) {
        if (mBypassed || left == nullptr) return;

        // Manual, user-placed bands — smoothed toward their target freq
        // (log-domain), gain (dB-domain) and Q, then baked into real SVF
        // coefficients once per block (recomputing SVF coeffs per-sample
        // would cost real CPU for no audible benefit at manual-EQ rates).
        //
        // onePoleCoeff(ms, frameCount) — not onePoleCoeff(ms) — matters here:
        // a one-pole coefficient derived assuming per-sample application but
        // then applied only once per block converges `blockSize` times slower
        // than the requested ms suggests, and silently ties the plugin's
        // actual smoothing speed to whatever buffer size the host happens to
        // use. Measured while investigating the air circuit (Task 5): a
        // 48kHz/512-sample-block Clarity 100%->0% sweep left mAirMixSmoothed
        // at ~94% of its starting value after 16000 samples (333ms) — nowhere
        // near converged despite a nominal 10ms time constant. Passing
        // frameCount folds "how many samples this one jump must cover" into
        // the coefficient so one block-rate update matches N per-sample
        // updates, regardless of block size.
        const double manualSmoothCoeff = onePoleCoeff(15.0, frameCount);
        for (int m = 0; m < kUrielAUMaxManualBands; ++m) {
            if (!mManualActive[m]) continue;
            double targetLogFreq = std::log(mManualFreqTarget[m]);
            mManualLogFreqSmoothed[m] += (targetLogFreq - mManualLogFreqSmoothed[m]) * manualSmoothCoeff;
            mManualGainSmoothed[m] += (mManualGainTarget[m] - mManualGainSmoothed[m]) * manualSmoothCoeff;
            mManualQSmoothed[m] += (mManualQTarget[m] - mManualQSmoothed[m]) * manualSmoothCoeff;
            double freq = std::exp(mManualLogFreqSmoothed[m]);

            // Dynamic EQ: fold the previous block's settled dynamic offset into
            // this band's gain, and refresh its detector bandpass + per-sample
            // attack/release coefficients. Exactly like the Auto-Resonance bank,
            // the offset is measured during the sample loop below and applied one
            // block later, which keeps this block-rate coefficient bake cheap.
            double effGain = mManualGainSmoothed[m];
            if (mManualDynamic[m]) {
                effGain += mManualDynOffsetDB[m];
                double detQ = std::clamp(mManualQSmoothed[m], 0.5, 6.0);
                mManualDetCoeffs[m] = makeSVFCoeffs(UrielFilterType::bandPass, freq, detQ, 0.0, mSampleRate);
                mManualDynAttackCoeff[m] = onePoleCoeff(mManualDynAttackMs[m], 1.0);
                mManualDynReleaseCoeff[m] = onePoleCoeff(mManualDynReleaseMs[m], 1.0);
                mManualDynEnvCoeff[m] = onePoleCoeff(4.0, 1.0);
            } else if (mManualSpectral[m]) {
                // Spectral dynamics: narrow centre detector vs. two wide shoulders.
                effGain += mManualDynOffsetDB[m];
                const double centerQ = std::clamp(mManualQSmoothed[m] * 1.5, 3.0, 8.0);
                const double fLo = std::clamp(freq / kSpecNeighborRatio, 20.0, mSampleRate * 0.49);
                const double fHi = std::clamp(freq * kSpecNeighborRatio, 20.0, mSampleRate * 0.49);
                mManualSpecCenterCoeffs[m] = makeSVFCoeffs(UrielFilterType::bandPass, freq, centerQ, 0.0, mSampleRate);
                mManualSpecLoCoeffs[m] = makeSVFCoeffs(UrielFilterType::bandPass, fLo, kSpecShoulderQ, 0.0, mSampleRate);
                mManualSpecHiCoeffs[m] = makeSVFCoeffs(UrielFilterType::bandPass, fHi, kSpecShoulderQ, 0.0, mSampleRate);
                mManualDynAttackCoeff[m] = onePoleCoeff(mManualDynAttackMs[m], 1.0);
                mManualDynReleaseCoeff[m] = onePoleCoeff(mManualDynReleaseMs[m], 1.0);
                mManualSpecEnvCoeff[m] = onePoleCoeff(12.0, 1.0);
            }

            const bool isCutType = (mManualType[m] == UrielFilterType::lowCut || mManualType[m] == UrielFilterType::highCut);
            if (isCutType && urielIsOnePoleSlope(mManualSlope[m])) {
                // 0 signals "use the one-pole path" to processManualBandChannel —
                // the cascade coeffs/stage count below are simply left alone.
                mManualOnePoleCoeffs[m] = makeOnePoleCoeffs(freq, mSampleRate);
                mManualActiveStages[m] = 0;
            } else if (isCutType) {
                int stages = urielSlopeStageCount(mManualSlope[m]);
                for (int s = 0; s < stages; ++s) {
                    double stageQ = urielButterworthStageQ(s, stages, mManualQSmoothed[m]);
                    mManualCoeffs[m][s] = makeSVFCoeffs(mManualType[m], freq, stageQ, effGain, mSampleRate);
                }
                mManualActiveStages[m] = stages;
            } else {
                // Every other band type: unchanged from before this phase —
                // always exactly one stage, at the user's own Q, never
                // Butterworth-rescaled (that scaling only makes sense for a
                // cascade, which only cut types ever form).
                mManualCoeffs[m][0] = makeSVFCoeffs(mManualType[m], freq, mManualQSmoothed[m], effGain, mSampleRate);
                mManualActiveStages[m] = 1;
            }
        }

        // Mix / output gain / Clarity / Drive / Resonance — smoothed in
        // their perceptual domains so host automation or a fast knob drag
        // can't zipper.
        mMixSmoothed += (mMixTarget - mMixSmoothed) * onePoleCoeff(10.0, frameCount);
        mOutputGainDBSmoothed += (mOutputGainDBTarget - mOutputGainDBSmoothed) * onePoleCoeff(10.0, frameCount);
        mAirMixSmoothed += (mAirMixTarget - mAirMixSmoothed) * onePoleCoeff(10.0, frameCount);
        mDriveSmoothed += (mDriveTarget - mDriveSmoothed) * onePoleCoeff(10.0, frameCount);
        mResonanceSmoothed += (mResonanceTarget - mResonanceSmoothed) * onePoleCoeff(10.0, frameCount);
        mUnmaskSmoothed += (mUnmaskTarget - mUnmaskSmoothed) * onePoleCoeff(10.0, frameCount);
        mResSharpnessSmoothed += (mResSharpnessTarget - mResSharpnessSmoothed) * onePoleCoeff(10.0, frameCount);
        mAutoResonance.updateBlock(mResonanceSmoothed, mResSharpnessSmoothed / 100.0);
        mUnmask.updateBlock(mUnmaskSmoothed);
        const double outputGainLinear = std::pow(10.0, mOutputGainDBSmoothed / 20.0);
        // 0.5..8.0 spans "barely there" to "obviously hot" — measured via a
        // standalone THD sweep before this was wired in, not just chosen by
        // ear. Below ~0.05% Drive the saturator takes its cheap matched-delay
        // bypass path instead (see UrielOversampledSaturator) — exactly
        // transparent, and free of the oversampling CPU cost, when unused.
        const double driveK = 0.5 + (mDriveSmoothed / 100.0) * 7.5;
        const bool engageSaturation = mDriveSmoothed > 0.05;

        // Auto-gain follows the dry/wet loudness with a slow (~80 ms) time
        // constant so it tracks the EQ's static level change, not the program.
        const double autoGainCoeff = onePoleCoeff(80.0, 1.0);

        // Solo/listen: an isolated bandpass at the soloed band's own freq/Q.
        const bool soloing = (mSoloBand >= 0 && mSoloBand < kUrielAUMaxManualBands && mManualActive[mSoloBand]);
        if (soloing) {
            double sf = std::exp(mManualLogFreqSmoothed[mSoloBand]);
            double sq = std::clamp(mManualQSmoothed[mSoloBand] * 1.5, 0.7, 8.0);
            mSoloCoeffs = makeSVFCoeffs(UrielFilterType::bandPass, sf, sq, 0.0, mSampleRate);
        }

        for (int n = 0; n < int(frameCount); ++n) {
            double dryL = left[n];
            double dryR = stereo ? right[n] : dryL;

            mInputPeakLeft.process(dryL);
            mInputPeakRight.process(dryR);

            double detIn = stereo ? 0.5 * (dryL + dryR) : dryL;
            mPreRingBuffer.write(float(detIn));

            // Dynamic EQ detection (feed-forward from the raw input, per active
            // dynamic band): bandpass the input at the band's region, follow its
            // rectified envelope, then drive the band's gain offset toward
            // static+range as it crosses threshold — attack when the move grows,
            // release when it shrinks. The offset is consumed by next block's
            // coefficient bake (see the manual-band loop above).
            for (int m = 0; m < kUrielAUMaxManualBands; ++m) {
                if (!mManualActive[m] || !mManualDynamic[m]) continue;
                double bp = processSVF(detIn, mManualDetState[m], mManualDetCoeffs[m]);
                double rect = std::fabs(bp);
                mManualDynEnv[m] += (rect - mManualDynEnv[m]) * mManualDynEnvCoeff[m];
                double envDB = 20.0 * std::log10(mManualDynEnv[m] + 1e-9);
                double over = envDB - mManualDynThresholdDB[m];
                double target = (mManualDynRangeDB[m] < 0.0)
                    ? std::clamp(-std::max(over, 0.0), mManualDynRangeDB[m], 0.0)   // duck when loud
                    : std::clamp(std::max(over, 0.0), 0.0, mManualDynRangeDB[m]);   // lift when loud
                double c = (std::fabs(target) > std::fabs(mManualDynOffsetDB[m]))
                    ? mManualDynAttackCoeff[m] : mManualDynReleaseCoeff[m];
                mManualDynOffsetDB[m] += (target - mManualDynOffsetDB[m]) * c;
            }

            // Spectral dynamics detection: prominence of the narrow centre over
            // its wide shoulders. A flat/broadband signal reads the narrow centre
            // BELOW the shoulder average (less integrated bandwidth) so prominence
            // is negative and nothing triggers; an isolated resonance reads far
            // above and gets a cut proportional to the excess, capped at |range|.
            // Feed-forward from the raw input -> unconditionally stable.
            for (int m = 0; m < kUrielAUMaxManualBands; ++m) {
                if (!mManualActive[m] || mManualDynamic[m] || !mManualSpectral[m]) continue;
                double cC  = std::fabs(processSVF(detIn, mManualSpecCenterState[m], mManualSpecCenterCoeffs[m]));
                double cLo = std::fabs(processSVF(detIn, mManualSpecLoState[m], mManualSpecLoCoeffs[m]));
                double cHi = std::fabs(processSVF(detIn, mManualSpecHiState[m], mManualSpecHiCoeffs[m]));
                mManualSpecEnvC[m]  += (cC  - mManualSpecEnvC[m])  * mManualSpecEnvCoeff[m];
                mManualSpecEnvLo[m] += (cLo - mManualSpecEnvLo[m]) * mManualSpecEnvCoeff[m];
                mManualSpecEnvHi[m] += (cHi - mManualSpecEnvHi[m]) * mManualSpecEnvCoeff[m];
                double baseline = 0.5 * (mManualSpecEnvLo[m] + mManualSpecEnvHi[m]);
                double prominenceDB = 20.0 * std::log10((mManualSpecEnvC[m] + 1e-9) / (baseline + 1e-9));
                double centerDB = 20.0 * std::log10(mManualSpecEnvC[m] + 1e-9);
                double amt = (centerDB > mManualDynThresholdDB[m])
                    ? std::max(prominenceDB - kSpecPromMarginDB, 0.0) * kSpecRatio : 0.0;
                double maxCut = std::fabs(mManualDynRangeDB[m]);
                double target = -std::min(amt, maxCut);      // spectral only ever cuts
                double c = (std::fabs(target) > std::fabs(mManualDynOffsetDB[m]))
                    ? mManualDynAttackCoeff[m] : mManualDynReleaseCoeff[m];
                mManualDynOffsetDB[m] += (target - mManualDynOffsetDB[m]) * c;
            }

            double wetL = dryL;
            double wetR = dryR;
            for (int m = 0; mManualBandsEnabled && m < kUrielAUMaxManualBands; ++m) {
                if (!mManualActive[m]) continue;

                // Mono has no L/R or Mid/Side distinction to route between —
                // wetR doesn't independently track a real second channel in
                // this mode (it's never updated below), so routing would be
                // meaningless here. Always just process the one channel.
                if (!stereo) {
                    wetL = processManualBandChannel(m, wetL, mManualLeftState[m], mManualOnePoleLeftState[m]);
                    continue;
                }

                switch (mManualRouting[m]) {
                    case UrielBandRouting::left:
                        wetL = processManualBandChannel(m, wetL, mManualLeftState[m], mManualOnePoleLeftState[m]);
                        break;
                    case UrielBandRouting::right:
                        wetR = processManualBandChannel(m, wetR, mManualRightState[m], mManualOnePoleRightState[m]);
                        break;
                    case UrielBandRouting::mid:
                    case UrielBandRouting::side: {
                        // Exact, lossless transform (mid+side=L, mid-side=R)
                        // around just this one band's processing step — not
                        // a persistent Mid/Side signal path, so a later band
                        // routed differently sees ordinary L/R again.
                        double mid = 0.5 * (wetL + wetR);
                        double side = 0.5 * (wetL - wetR);
                        if (mManualRouting[m] == UrielBandRouting::mid) {
                            mid = processManualBandChannel(m, mid, mManualLeftState[m], mManualOnePoleLeftState[m]);
                        } else {
                            side = processManualBandChannel(m, side, mManualLeftState[m], mManualOnePoleLeftState[m]);
                        }
                        wetL = mid + side;
                        wetR = mid - side;
                        break;
                    }
                    case UrielBandRouting::stereo:
                    default:
                        wetL = processManualBandChannel(m, wetL, mManualLeftState[m], mManualOnePoleLeftState[m]);
                        wetR = processManualBandChannel(m, wetR, mManualRightState[m], mManualOnePoleRightState[m]);
                        break;
                }
            }

            // Auto Resonance: dynamic, momentary correction — after the
            // static manual bands (fix what's always wrong first), before
            // Drive/the air circuit (add character to an already-clean
            // signal). Detection runs on a mono sum regardless of channel
            // count (one shared reduction amount applied to both channels,
            // like a typical mono-detected multiband dynamics processor);
            // the actual correction filters still run independently per
            // channel via apply()'s own L/R state.
            mAutoResonance.detect(stereo ? 0.5 * (wetL + wetR) : wetL);
            mAutoResonance.apply(wetL, wetR);

            // Unmask: duck this track wherever the SIDECHAIN is present, carving
            // room for the other source. Detection is on the sidechain only (a
            // mono sum), the ducking bells run per-channel on the main signal.
            double scMono = (scL != nullptr)
                ? (scStereo && scR != nullptr ? 0.5 * (double(scL[n]) + double(scR[n])) : double(scL[n]))
                : 0.0;
            mUnmask.detect(scMono);
            mUnmask.apply(wetL, wetR);

            // Drive: optional 4x-oversampled asymmetric saturation, after
            // the tone shaping and before the final sweetening stage below.
            // Always runs through a fixed-length delay (engaged or not), so
            // the plugin's overall latency never changes with the Drive
            // setting — the dry reference for the Mix blend at the bottom
            // is delayed to match, or that blend would combine two
            // time-offset copies of the same signal (a comb filter).
            wetL = mSaturatorLeft.process(wetL, driveK, engageSaturation);
            if (stereo) wetR = mSaturatorRight.process(wetR, driveK, engageSaturation);
            double dryLAligned = mDryDelayLeft.process(dryL);
            double dryRAligned = stereo ? mDryDelayRight.process(dryR) : dryLAligned;

            // Permanent parallel air circuit: blend in only a fraction of the
            // shelved signal (not the full shelf), so it opens up the top end
            // without ever sounding like an obvious, separate EQ move. The
            // fraction itself is user-adjustable via Clarity.
            double airL = processSVF(wetL, mAirLeftState, mAirCoeffs);
            wetL += mAirMixSmoothed * (airL - wetL);
            if (stereo) {
                double airR = processSVF(wetR, mAirRightState, mAirCoeffs);
                wetR += mAirMixSmoothed * (airR - wetR);
            }

            // Auto-gain: match the EQ'd signal's loudness back to the dry so an
            // A/B against bypass is level-matched (no "louder = better" bias).
            if (mAutoGain) {
                double dms = dryLAligned * dryLAligned + (stereo ? dryRAligned * dryRAligned : dryLAligned * dryLAligned);
                double wms = wetL * wetL + (stereo ? wetR * wetR : wetL * wetL);
                mDryMS += (dms - mDryMS) * autoGainCoeff;
                mWetMS += (wms - mWetMS) * autoGainCoeff;
                double agScale = std::clamp(std::sqrt((mDryMS + 1e-12) / (mWetMS + 1e-12)), 0.25, 4.0);
                wetL *= agScale;
                if (stereo) wetR *= agScale;
            }

            double outL = (dryLAligned * (1.0 - mMixSmoothed) + wetL * mMixSmoothed) * outputGainLinear;
            double outR = (dryRAligned * (1.0 - mMixSmoothed) + wetR * mMixSmoothed) * outputGainLinear;

            // Solo/listen: replace the output with just the soloed band's region.
            if (soloing) {
                outL = processSVF(dryL, mSoloStateLeft, mSoloCoeffs);
                outR = stereo ? processSVF(dryR, mSoloStateRight, mSoloCoeffs) : outL;
            }

            mPostRingBuffer.write(float(stereo ? 0.5 * (outL + outR) : outL));

            // Guard against NaN/Inf before anything downstream (including
            // the meters) ever sees these values — a NaN fed into the
            // loudness filter's history would poison every future reading
            // forever, since NaN propagates through a biquad's state
            // indefinitely, not just for one sample.
            double finalL = std::isfinite(outL) ? outL : 0.0;
            double finalR = std::isfinite(outR) ? outR : 0.0;
            mOutputPeakLeft.process(finalL);
            mOutputPeakRight.process(finalR);
            mOutputLoudness.process(finalL, finalR, stereo);

            left[n] = float(finalL);
            if (stereo) right[n] = float(finalR);
        }
    }

private:
    // The coefficient for one one-pole update that covers `numSamples`
    // samples' worth of ground at once — not just one sample. Applying a
    // per-sample-derived coefficient (numSamples=1) only once per block call
    // makes real convergence speed `blockSize` times slower than `ms`
    // requests, and host-buffer-size-dependent; folding numSamples in here
    // keeps the once-per-block call site correct regardless of block size.
    double onePoleCoeff(double ms, double numSamples) const {
        double t = std::max(ms, 0.01) * 0.001 * mSampleRate;
        return 1.0 - std::exp(-std::max(numSamples, 1.0) / std::max(t, 1.0));
    }

    // Runs manual band `m`'s full processing chain against one running
    // channel value — either the adjustable-slope cascade (1-4 SVF stages,
    // chained output-to-input) or, for a 6dB/oct Low/High Cut, the separate
    // one-pole path. Every other band type always takes the 1-stage cascade
    // branch, identical to how every manual band was processed before this
    // phase. Shared by all four routing cases below (stereo/left/right/
    // mid-or-side) so the cascade-vs-one-pole decision lives in exactly one
    // place.
    inline double processManualBandChannel(int m, double x, std::array<UrielSVFState, kUrielMaxSlopeStages> &svfStates, UrielOnePoleState &onePoleState) {
        if (mManualActiveStages[m] == 0) {
            return mManualType[m] == UrielFilterType::lowCut
                ? processOnePoleHighpass(x, onePoleState, mManualOnePoleCoeffs[m])
                : processOnePoleLowpass(x, onePoleState, mManualOnePoleCoeffs[m]);
        }
        double y = x;
        for (int s = 0; s < mManualActiveStages[m]; ++s) {
            y = processSVF(y, svfStates[s], mManualCoeffs[m][s]);
        }
        return y;
    }

    double mSampleRate = 44100.0;
    AUAudioFrameCount mMaxFrames = 1024;
    bool mBypassed = false;

    double mMixTarget = 1.0;
    double mMixSmoothed = 1.0;
    double mOutputGainDBTarget = 0.0;
    double mOutputGainDBSmoothed = 0.0;
    double mAirMixTarget = kUrielAirMix; // Clarity defaults to 100%
    double mAirMixSmoothed = kUrielAirMix;
    double mDriveTarget = 0.0; // Drive defaults to 0% — off unless the user opts in
    double mDriveSmoothed = 0.0;
    // Not smoothed like the params above — an indexed/discrete choice
    // (Off/2x/4x/8x/16x), so there's no meaningful "halfway between 4x and
    // 8x" to ease through. Defaults to 2 (4x), matching both this member's
    // own default and the Oversampling AUParameter's defaultValue: this
    // project's only oversampling depth before this parameter existed.
    int mOversamplingStages = 2;
    double mResonanceTarget = 0.0; // Resonance defaults to 0% — off unless the user opts in
    double mResonanceSmoothed = 0.0;
    double mUnmaskTarget = 0.0;    // Unmask defaults to 0% — off unless a sidechain is used
    double mUnmaskSmoothed = 0.0;
    double mResSharpnessTarget = 50.0;   // Auto Resonance sharpness, default mid
    double mResSharpnessSmoothed = 50.0;

    // Auto-gain: compensate the EQ's own loudness change (smoothed dry/wet MS).
    bool mAutoGain = false;
    double mDryMS = 0.0, mWetMS = 0.0;

    bool mManualBandsEnabled = true;   // false = Spectral mode (bands done in the wrapper)

    // Per-band solo/listen: when >= 0, the output is replaced by an isolated
    // bandpass of the input at that band's region, so you hear what it acts on.
    int mSoloBand = -1;
    UrielSVFCoeffs mSoloCoeffs{};
    UrielSVFState mSoloStateLeft{};
    UrielSVFState mSoloStateRight{};

    UrielAutoResonanceBank mAutoResonance;
    UrielUnmaskBank mUnmask;

    UrielPeakMeter mInputPeakLeft;
    UrielPeakMeter mInputPeakRight;
    UrielPeakMeter mOutputPeakLeft;
    UrielPeakMeter mOutputPeakRight;
    UrielLoudnessMeter mOutputLoudness;

    UrielRingBuffer mPreRingBuffer;
    UrielRingBuffer mPostRingBuffer;

    UrielOversampledSaturator mSaturatorLeft;
    UrielOversampledSaturator mSaturatorRight;
    // Keeps the "dry" reference used in the final Mix blend time-aligned
    // with wetL/wetR, which always carries the saturator's fixed latency
    // (even when Drive is bypassed) — see UrielOversampledSaturator.
    UrielDelayLine mDryDelayLeft;
    UrielDelayLine mDryDelayRight;

    std::array<bool, kUrielAUMaxManualBands> mManualActive{};
    std::array<UrielFilterType, kUrielAUMaxManualBands> mManualType{};
    std::array<UrielBandRouting, kUrielAUMaxManualBands> mManualRouting{}; // zero-init = stereo, matching prior behavior exactly
    std::array<UrielFilterSlope, kUrielAUMaxManualBands> mManualSlope{}; // zero-init = db12, matching prior (single-stage) behavior exactly
    std::array<double, kUrielAUMaxManualBands> mManualFreqTarget{};
    std::array<double, kUrielAUMaxManualBands> mManualLogFreqSmoothed{};
    std::array<double, kUrielAUMaxManualBands> mManualGainTarget{};
    std::array<double, kUrielAUMaxManualBands> mManualGainSmoothed{};
    std::array<double, kUrielAUMaxManualBands> mManualQTarget{};
    std::array<double, kUrielAUMaxManualBands> mManualQSmoothed{};
    // Up to kUrielMaxSlopeStages cascaded stages per band — only Low/High
    // Cut bands above 12dB/oct ever use more than stage[0]. mManualActiveStages
    // holds how many of them are actually live for a given band each block
    // (0 means "use the one-pole path below instead," 1-4 otherwise).
    std::array<std::array<UrielSVFCoeffs, kUrielMaxSlopeStages>, kUrielAUMaxManualBands> mManualCoeffs{};
    std::array<std::array<UrielSVFState, kUrielMaxSlopeStages>, kUrielAUMaxManualBands> mManualLeftState{};
    std::array<std::array<UrielSVFState, kUrielMaxSlopeStages>, kUrielAUMaxManualBands> mManualRightState{};
    std::array<int, kUrielAUMaxManualBands> mManualActiveStages{};
    std::array<UrielOnePoleCoeffs, kUrielAUMaxManualBands> mManualOnePoleCoeffs{};
    std::array<UrielOnePoleState, kUrielAUMaxManualBands> mManualOnePoleLeftState{};
    std::array<UrielOnePoleState, kUrielAUMaxManualBands> mManualOnePoleRightState{};

    // Per-band Dynamic EQ. All zero-init = inert (mManualDynamic false, range 0),
    // so every prior behavior is byte-for-byte unchanged until a band opts in.
    std::array<bool, kUrielAUMaxManualBands> mManualDynamic{};
    std::array<double, kUrielAUMaxManualBands> mManualDynThresholdDB{};
    std::array<double, kUrielAUMaxManualBands> mManualDynRangeDB{};
    std::array<double, kUrielAUMaxManualBands> mManualDynAttackMs{};
    std::array<double, kUrielAUMaxManualBands> mManualDynReleaseMs{};
    std::array<UrielSVFCoeffs, kUrielAUMaxManualBands> mManualDetCoeffs{};
    std::array<UrielSVFState, kUrielAUMaxManualBands> mManualDetState{};
    std::array<double, kUrielAUMaxManualBands> mManualDynEnv{};        // rectified detector envelope (linear)
    std::array<double, kUrielAUMaxManualBands> mManualDynOffsetDB{};   // smoothed applied gain offset
    std::array<double, kUrielAUMaxManualBands> mManualDynEnvCoeff{};
    std::array<double, kUrielAUMaxManualBands> mManualDynAttackCoeff{};
    std::array<double, kUrielAUMaxManualBands> mManualDynReleaseCoeff{};

    // Per-band Spectral Dynamics (Pro-Q "Make Spectral"). A spectral band reacts
    // to a TONAL PEAK sitting above its spectral neighbours (even a perfectly
    // steady one) rather than to the band's broadband level like a dynamic band.
    // Detection = a narrow bandpass at the centre vs. two wider bandpasses on the
    // shoulders (±~0.8 oct); the narrow-band captures a concentrated resonance
    // while the wider shoulders measure the local floor, so a flat/broadband
    // signal reads LOWER at the narrow centre (less integrated bandwidth) and
    // never triggers, while an isolated peak reads far higher and gets cut. The
    // reduction reuses mManualDynOffsetDB + the dyn attack/release coeffs (a band
    // is dynamic XOR spectral), so range 0 stays an exact no-op the same way.
    std::array<bool, kUrielAUMaxManualBands> mManualSpectral{};
    std::array<UrielSVFCoeffs, kUrielAUMaxManualBands> mManualSpecCenterCoeffs{};
    std::array<UrielSVFCoeffs, kUrielAUMaxManualBands> mManualSpecLoCoeffs{};
    std::array<UrielSVFCoeffs, kUrielAUMaxManualBands> mManualSpecHiCoeffs{};
    std::array<UrielSVFState, kUrielAUMaxManualBands> mManualSpecCenterState{};
    std::array<UrielSVFState, kUrielAUMaxManualBands> mManualSpecLoState{};
    std::array<UrielSVFState, kUrielAUMaxManualBands> mManualSpecHiState{};
    std::array<double, kUrielAUMaxManualBands> mManualSpecEnvC{};
    std::array<double, kUrielAUMaxManualBands> mManualSpecEnvLo{};
    std::array<double, kUrielAUMaxManualBands> mManualSpecEnvHi{};
    std::array<double, kUrielAUMaxManualBands> mManualSpecEnvCoeff{};

    UrielSVFCoeffs mAirCoeffs{};
    UrielSVFState mAirLeftState{};
    UrielSVFState mAirRightState{};
};
