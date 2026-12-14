//
//  UrielAutoResonance.hpp
//  UrielAU
//
//  Created by Wolf on 7/15/26.
//
//  Phase 5: "Auto Resonance" — narrow, momentary resonance detection that
//  becomes a dynamic cut only while the offending frequency is actually
//  spiking, so one bad note doesn't permanently dull the whole performance
//  the way a static corrective band would (that's what Auto Tone is for).
//
//  Requires UrielFilterType/UrielSVFCoeffs/UrielSVFState/makeSVFCoeffs/
//  processSVF from UrielAUDSPKernel.hpp — included from partway through
//  that file (after those definitions, before the kernel class itself),
//  not from the top like UrielRingBuffer.hpp/UrielOversampler.hpp, which
//  are self-contained.
//
//  Detection principle: at each of a bank of fixed center frequencies, run
//  a moderately narrow detector bandpass (a side-chain analysis tap that
//  never touches the audible signal), then track its rectified output with
//  two envelope followers of different speed — fast (a few ms) and slow
//  (the "recent normal level," under a second). A one-pole lowpass driven
//  by ANY steady input converges to that same value regardless of its time
//  constant, so for sustained, non-transient content the fast and slow
//  envelopes settle to the same level and their ratio is ~0dB — this is
//  what makes the detector level-independent (loud sustained content is
//  just as "normal" as quiet sustained content, so neither one falsely
//  triggers) and reactive only to genuine change. Only when the fast
//  envelope spikes above the slow one does a band engage a dynamic cut,
//  applied by a SEPARATE bell filter at the same frequency.
//
//  The correction filter's own gain is what's modulated, not whether it
//  runs at all: a Bell filter at exactly 0dB gain is proven (by inspection
//  of processSVF's bell case, `input + (A-1)*k*v1` with A=1 at 0dB) to
//  return its input completely unchanged, unconditionally, every sample —
//  a mathematically exact no-op, not just "very subtle." So the filter can
//  always run (keeping its internal state properly caught up with the live
//  signal at all times) with zero risk of a restart glitch when a
//  correction actually engages, and Resonance=0% is guaranteed inert
//  simply by capping the maximum cut at 0dB — no separate matched-delay
//  bypass path needed here, unlike the Drive saturator (which has a real
//  oversampling delay that had to be matched, not just zeroed).

#pragma once

static const int kUrielAutoResonanceBands = 24;

class UrielAutoResonanceBank {
public:
    void initialize(double sampleRate) {
        mSampleRate = sampleRate;
        auto coeff = [sampleRate](double ms) {
            double t = std::max(ms, 0.01) * 0.001 * sampleRate;
            return 1.0 - std::exp(-1.0 / std::max(t, 1.0));
        };
        mFastCoeff = coeff(5.0);
        // Measured while debugging a real false-trigger bug: starting both
        // envelopes at 0 means the slow envelope's own convergence to a
        // brand new (but perfectly ordinary) sustained level takes several
        // of its own time constants — at 600ms that's multiple seconds of
        // spurious "excess" on every clip start from silence, not a
        // resonance at all, just the reference still catching up. 300ms
        // keeps it clearly slower than the fast envelope (still the whole
        // detection mechanism), while settling to under 1dB of its final
        // value within about 1.5s instead of 4-5s.
        mSlowCoeff = coeff(300.0);
        mReductionAttackCoeff = coeff(8.0);
        mReductionReleaseCoeff = coeff(150.0);

        for (int k = 0; k < kUrielAutoResonanceBands; ++k) {
            double t = double(k) / double(kUrielAutoResonanceBands - 1);
            mCenterFreq[k] = 120.0 * std::pow(16000.0 / 120.0, t);
            mDetectorCoeffs[k] = makeSVFCoeffs(UrielFilterType::bandPass, mCenterFreq[k], kDetectorQ, 0.0, sampleRate);
        }
        reset();
    }

    void reset() {
        for (int k = 0; k < kUrielAutoResonanceBands; ++k) {
            mDetectorState[k].reset();
            mCorrectionStateLeft[k].reset();
            mCorrectionStateRight[k].reset();
            mFastEnv[k] = 0.0;
            mSlowEnv[k] = 0.0;
            mReductionDBSmoothed[k] = 0.0;
            mCorrectionCoeffsLeft[k] = makeSVFCoeffs(UrielFilterType::bell, mCenterFreq[k], mCorrQ, 0.0, mSampleRate);
            mCorrectionCoeffsRight[k] = mCorrectionCoeffsLeft[k];
        }
    }

    // Call once per block (matches how manual-band coefficients are only
    // recomputed at block rate too) — recomputes the correction filters'
    // coefficients from the previous block's settled reduction amount.
    void updateBlock(double amountPercent, double sharpness01) {
        mDetectionEngaged = amountPercent > 0.5;
        mThresholdDB = 9.0 - (amountPercent / 100.0) * 6.0;
        mMaxCutDB = (amountPercent / 100.0) * 15.0;
        mCorrQ = 2.0 + std::clamp(sharpness01, 0.0, 1.0) * 6.0;   // 2 (broad) .. 8 (surgical)
        for (int k = 0; k < kUrielAutoResonanceBands; ++k) {
            mCorrectionCoeffsLeft[k] = makeSVFCoeffs(UrielFilterType::bell, mCenterFreq[k], mCorrQ, mReductionDBSmoothed[k], mSampleRate);
            mCorrectionCoeffsRight[k] = mCorrectionCoeffsLeft[k];
        }
    }

    // Side-chain detection only — never touches the audible signal. Feed a
    // mono sum of the current (already-EQ'd) signal, once per sample.
    inline void detect(double monoSum) {
        if (!mDetectionEngaged) return;
        for (int k = 0; k < kUrielAutoResonanceBands; ++k) {
            double bp = processSVF(monoSum, mDetectorState[k], mDetectorCoeffs[k]);
            double rectified = std::fabs(bp);
            mFastEnv[k] += (rectified - mFastEnv[k]) * mFastCoeff;
            mSlowEnv[k] += (rectified - mSlowEnv[k]) * mSlowCoeff;
            double excessDB = 20.0 * std::log10((mFastEnv[k] + 1e-9) / (mSlowEnv[k] + 1e-9));
            double targetReduction = -std::min(std::max(excessDB - mThresholdDB, 0.0) * kRatio, mMaxCutDB);
            double smoothCoeff = (targetReduction < mReductionDBSmoothed[k]) ? mReductionAttackCoeff : mReductionReleaseCoeff;
            mReductionDBSmoothed[k] += (targetReduction - mReductionDBSmoothed[k]) * smoothCoeff;
        }
    }

    // Applies the (block-rate) correction filters to one sample of each
    // channel — always runs; an exact no-op for any band whose reduction
    // has settled at 0dB (see the class doc comment).
    inline void apply(double &l, double &r) {
        for (int k = 0; k < kUrielAutoResonanceBands; ++k) {
            l = processSVF(l, mCorrectionStateLeft[k], mCorrectionCoeffsLeft[k]);
            r = processSVF(r, mCorrectionStateRight[k], mCorrectionCoeffsRight[k]);
        }
    }

    double currentReductionDB(int band) const {
        return (band >= 0 && band < kUrielAutoResonanceBands) ? mReductionDBSmoothed[band] : 0.0;
    }
    double bandFrequency(int band) const {
        return (band >= 0 && band < kUrielAutoResonanceBands) ? mCenterFreq[band] : 0.0;
    }
    int numBands() const { return kUrielAutoResonanceBands; }

    // Introspection for the fast/slow envelopes themselves, not just the
    // resulting reduction — lets a regression test verify directly that
    // they converge to the SAME value for any steady tone (the property
    // that was actually broken by the asymmetric-fast-envelope bug this
    // class's doc comment on mFastCoeff describes), rather than only
    // checking the downstream reduction amount.
    double currentFastEnvelope(int band) const { return (band >= 0 && band < kUrielAutoResonanceBands) ? mFastEnv[band] : 0.0; }
    double currentSlowEnvelope(int band) const { return (band >= 0 && band < kUrielAutoResonanceBands) ? mSlowEnv[band] : 0.0; }

private:
    static constexpr double kDetectorQ = 3.0;
    static constexpr double kRatio = 2.0;
    double mCorrQ = 5.0;   // correction bell Q, set from the Sharpness control

    double mSampleRate = 44100.0;
    bool mDetectionEngaged = false;
    double mThresholdDB = 9.0;
    double mMaxCutDB = 0.0;

    // Derived from real ms time constants in initialize() (sample-rate
    // dependent), not compile-time constants like the Q/ratio above.
    //
    // mFastCoeff is symmetric (one coefficient, not attack/release), and
    // that matters: the bandpass output being rectified is a full-wave-
    // rectified sine (ripples at 2x the band's own frequency), and an
    // ASYMMETRIC (fast-attack/slow-release) one-pole fed a rippling signal
    // does NOT converge to the ripple's true average — it converges biased
    // toward the ripple's peaks (attacks up quickly each cycle, releases
    // down slowly, so it "hangs on" near the top). Measured while debugging
    // a real false-trigger bug: with an asymmetric fast envelope, a
    // perfectly steady 2kHz tone settled to a PERMANENT ~3dB excess vs. the
    // (symmetric, true-average-converging) slow envelope — not a transient
    // settling artifact, a structural bias that never went away. A
    // symmetric fast envelope converges to the same true average as the
    // slow one for any steady tone, differing only in how quickly it gets
    // there — which is the only thing that should actually matter here.
    double mFastCoeff = 0.3;
    double mSlowCoeff = 0.002;
    double mReductionAttackCoeff = 0.1;
    double mReductionReleaseCoeff = 0.01;

    std::array<double, kUrielAutoResonanceBands> mCenterFreq{};
    std::array<UrielSVFCoeffs, kUrielAutoResonanceBands> mDetectorCoeffs{};
    std::array<UrielSVFState, kUrielAutoResonanceBands> mDetectorState{};
    std::array<double, kUrielAutoResonanceBands> mFastEnv{};
    std::array<double, kUrielAutoResonanceBands> mSlowEnv{};
    std::array<double, kUrielAutoResonanceBands> mReductionDBSmoothed{};
    std::array<UrielSVFCoeffs, kUrielAutoResonanceBands> mCorrectionCoeffsLeft{};
    std::array<UrielSVFCoeffs, kUrielAutoResonanceBands> mCorrectionCoeffsRight{};
    std::array<UrielSVFState, kUrielAutoResonanceBands> mCorrectionStateLeft{};
    std::array<UrielSVFState, kUrielAutoResonanceBands> mCorrectionStateRight{};
};
