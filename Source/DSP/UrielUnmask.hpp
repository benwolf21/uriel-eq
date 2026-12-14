//
//  UrielUnmask.hpp
//  UrielJUCE
//
//  Cross-track UNMASKING (the "make room for the other track" processor that a
//  clean EQ like Pro-Q deliberately doesn't do — Soothe-X / TrackSpacer
//  territory). A bank of bandpass detectors measures the energy of a SIDECHAIN
//  input per frequency region; wherever the sidechain is present, a matching
//  bell on the MAIN signal ducks by up to the Unmask amount — carving the
//  sidechain's spectral shape out of this track so the two stop fighting.
//
//  Built on the exact detector-bandpass + envelope-follower + per-block
//  coefficient-bake structure the Auto-Resonance bank already uses (and which
//  is numerically tested), so a bell sitting at 0 dB is a mathematically exact
//  no-op. Detection is feed-forward from the sidechain only (never the main),
//  so there is no gain-change feedback loop and it stays unconditionally stable.
//  Requires UrielFilterType/UrielSVFCoeffs/UrielSVFState/makeSVFCoeffs/
//  processSVF — included from the kernel after those are defined.
//

#pragma once

static const int kUrielUnmaskBands = 24;

class UrielUnmaskBank {
public:
    void initialize(double sampleRate) {
        mSampleRate = sampleRate;
        auto coeff = [sampleRate](double ms) {
            double t = std::max(ms, 0.01) * 0.001 * sampleRate;
            return 1.0 - std::exp(-1.0 / std::max(t, 1.0));
        };
        mDetCoeff = coeff(3.0);           // fast sidechain level detection
        mAttackCoeff = coeff(6.0);
        mReleaseCoeff = coeff(90.0);

        for (int k = 0; k < kUrielUnmaskBands; ++k) {
            double t = double(k) / double(kUrielUnmaskBands - 1);
            mCenterFreq[k] = 100.0 * std::pow(16000.0 / 100.0, t);   // 100 Hz .. 16 kHz, log
            mDetCoeffs[k] = makeSVFCoeffs(UrielFilterType::bandPass, mCenterFreq[k], kDetectorQ, 0.0, sampleRate);
        }
        reset();
    }

    void reset() {
        for (int k = 0; k < kUrielUnmaskBands; ++k) {
            mDetState[k].reset();
            mCorrStateLeft[k].reset();
            mCorrStateRight[k].reset();
            mScEnv[k] = 0.0;
            mReductionDB[k] = 0.0;
            mCorrCoeffsLeft[k] = makeSVFCoeffs(UrielFilterType::bell, mCenterFreq[k], mCorrQ, 0.0, mSampleRate);
            mCorrCoeffsRight[k] = mCorrCoeffsLeft[k];
        }
    }

    // Once per block: how deep can we cut (Unmask amount), and refresh each
    // correction bell from the previous block's settled reduction.
    void updateBlock(double amountPercent) {
        mEngaged = amountPercent > 0.5;
        mDepthDB = (amountPercent / 100.0) * 15.0;   // up to 15 dB of ducking per band
        for (int k = 0; k < kUrielUnmaskBands; ++k) {
            mCorrCoeffsLeft[k] = makeSVFCoeffs(UrielFilterType::bell, mCenterFreq[k], mCorrQ, mReductionDB[k], mSampleRate);
            mCorrCoeffsRight[k] = mCorrCoeffsLeft[k];
        }
    }

    // Feed the sidechain mono sum, once per sample. Drives each band's target
    // cut toward -depth in proportion to how far the sidechain sits above a
    // fixed presence threshold — attack when the cut grows, release when it
    // relaxes.
    inline void detect(double sidechainMono) {
        if (!mEngaged) return;
        for (int k = 0; k < kUrielUnmaskBands; ++k) {
            double bp = processSVF(sidechainMono, mDetState[k], mDetCoeffs[k]);
            double rect = std::fabs(bp);
            mScEnv[k] += (rect - mScEnv[k]) * mDetCoeff;
            double scDB = 20.0 * std::log10(mScEnv[k] + 1e-9);
            double over = scDB - kThresholdDB;
            double target = -std::min(std::max(over, 0.0) * kRatio, mDepthDB);
            double c = (target < mReductionDB[k]) ? mAttackCoeff : mReleaseCoeff;
            mReductionDB[k] += (target - mReductionDB[k]) * c;
        }
    }

    // Apply the ducking bells to one sample of each channel. Only runs while
    // engaged; every settled-at-0dB bell is an exact no-op regardless.
    inline void apply(double &l, double &r) {
        if (!mEngaged) return;
        for (int k = 0; k < kUrielUnmaskBands; ++k) {
            l = processSVF(l, mCorrStateLeft[k], mCorrCoeffsLeft[k]);
            r = processSVF(r, mCorrStateRight[k], mCorrCoeffsRight[k]);
        }
    }

    int numBands() const { return kUrielUnmaskBands; }
    double bandFrequency(int band) const {
        return (band >= 0 && band < kUrielUnmaskBands) ? mCenterFreq[band] : 0.0;
    }
    double bandReductionDB(int band) const {
        return (band >= 0 && band < kUrielUnmaskBands) ? mReductionDB[band] : 0.0;
    }

private:
    static constexpr double kDetectorQ = 3.5;       // tighter per-band detection -> less cross-band leakage
    static constexpr double kThresholdDB = -35.0;   // only duck where the sidechain is genuinely present
    static constexpr double kRatio = 1.0;
    double mCorrQ = 3.0;

    double mSampleRate = 44100.0;
    bool mEngaged = false;
    double mDepthDB = 0.0;
    double mDetCoeff = 0.3, mAttackCoeff = 0.1, mReleaseCoeff = 0.01;

    std::array<double, kUrielUnmaskBands> mCenterFreq{};
    std::array<UrielSVFCoeffs, kUrielUnmaskBands> mDetCoeffs{};
    std::array<UrielSVFState, kUrielUnmaskBands> mDetState{};
    std::array<double, kUrielUnmaskBands> mScEnv{};
    std::array<double, kUrielUnmaskBands> mReductionDB{};
    std::array<UrielSVFCoeffs, kUrielUnmaskBands> mCorrCoeffsLeft{};
    std::array<UrielSVFCoeffs, kUrielUnmaskBands> mCorrCoeffsRight{};
    std::array<UrielSVFState, kUrielUnmaskBands> mCorrStateLeft{};
    std::array<UrielSVFState, kUrielUnmaskBands> mCorrStateRight{};
};
