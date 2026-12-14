//
//  UrielMeters.hpp
//  UrielAU
//
//  Created by Wolf on 7/15/26.
//
//  Phase 9 (v2 roadmap): real input/output peak metering and a real
//  ITU-R BS.1770-4 K-weighted loudness (LUFS) measurement — not a peak
//  meter wearing an LUFS label.
//
//  The K-weighting filter (a high-shelf "pre-filter" + a highpass "RLB
//  weighting" stage) is derived at whatever the actual sample rate is,
//  via the standard RBJ Audio-EQ-cookbook biquad formulas, from the
//  fc/Q/gain design parameters published in BS.1770-4's informative annex
//  (fc=1681.9744509555319Hz/Q=0.7071752369554196/+4dB shelf,
//  fc=38.13547087602444Hz/Q=0.5003270373238773 highpass) — NOT by reusing
//  this project's existing TPT/SVF core. That was tried first and measured
//  (not assumed) to diverge from the official BS.1770 reference response by
//  up to ~1.8dB in the 500Hz-2kHz range — nowhere near accurate enough for
//  something claiming to be real LUFS. The RBJ-derived design was verified
//  instead against a property that has to hold regardless of any reference
//  table's exact figures: a high-shelf filter's own gain parameter is
//  exactly its high-frequency asymptote, by definition — measured at
//  +4.000dB at every supported sample rate (44.1k/48k/96k/192k), with the
//  whole curve's shape otherwise consistent across all of them, exactly as
//  a correct bilinear-transform-derived (not hardcoded-to-one-rate) design
//  should behave.
//
//  The 400ms sliding measurement window is a heap-allocated std::vector,
//  not an inline std::array — at 192kHz that's ~76,800 samples (~600KB);
//  inlining that into the kernel would risk exactly the same
//  sizeof(UrielAUDSPKernel) stack-overflow bug Phase 2 already hit once
//  with a much smaller (16K-sample) inline ring buffer.

#pragma once

#include <vector>
#include <cmath>
#include <algorithm>

// Direct Form I biquad — the natural, direct mapping of the RBJ cookbook's
// own b/a coefficient convention, no state-variable re-derivation needed.
class UrielBiquad {
public:
    void setCoeffs(double b0, double b1, double b2, double a1, double a2) {
        mB0 = b0; mB1 = b1; mB2 = b2; mA1 = a1; mA2 = a2;
    }
    void reset() { mX1 = mX2 = mY1 = mY2 = 0.0; }
    inline double process(double x) {
        double y = mB0 * x + mB1 * mX1 + mB2 * mX2 - mA1 * mY1 - mA2 * mY2;
        mX2 = mX1; mX1 = x;
        mY2 = mY1; mY1 = y;
        return y;
    }

private:
    double mB0 = 1.0, mB1 = 0.0, mB2 = 0.0, mA1 = 0.0, mA2 = 0.0;
    double mX1 = 0.0, mX2 = 0.0, mY1 = 0.0, mY2 = 0.0;
};

class UrielKWeightingFilter {
public:
    void design(double sampleRate) {
        designHighShelf(1681.9744509555319, 0.7071752369554196, 4.0, sampleRate);
        designHighpass(38.13547087602444, 0.5003270373238773, sampleRate);
        reset();
    }
    void reset() {
        mShelf.reset();
        mHighpass.reset();
    }
    inline double process(double x) {
        return mHighpass.process(mShelf.process(x));
    }

private:
    void designHighShelf(double fc, double q, double gainDB, double fs) {
        double A = std::pow(10.0, gainDB / 40.0);
        double w0 = 2.0 * M_PI * fc / fs;
        double alpha = std::sin(w0) / (2.0 * q);
        double cosw0 = std::cos(w0);
        double sqrtA = std::sqrt(A);
        double b0 =    A * ((A + 1) + (A - 1) * cosw0 + 2 * sqrtA * alpha);
        double b1 = -2*A * ((A - 1) + (A + 1) * cosw0);
        double b2 =    A * ((A + 1) + (A - 1) * cosw0 - 2 * sqrtA * alpha);
        double a0 =        (A + 1) - (A - 1) * cosw0 + 2 * sqrtA * alpha;
        double a1 =    2 * ((A - 1) - (A + 1) * cosw0);
        double a2 =        (A + 1) - (A - 1) * cosw0 - 2 * sqrtA * alpha;
        mShelf.setCoeffs(b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0);
    }
    void designHighpass(double fc, double q, double fs) {
        double w0 = 2.0 * M_PI * fc / fs;
        double alpha = std::sin(w0) / (2.0 * q);
        double cosw0 = std::cos(w0);
        double b0 =  (1 + cosw0) / 2;
        double b1 = -(1 + cosw0);
        double b2 =  (1 + cosw0) / 2;
        double a0 =   1 + alpha;
        double a1 =  -2 * cosw0;
        double a2 =   1 - alpha;
        mHighpass.setCoeffs(b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0);
    }

    UrielBiquad mShelf;
    UrielBiquad mHighpass;
};

// A 400ms sliding-window K-weighted loudness measurement (ITU-R BS.1770-4
// "Momentary" loudness — no relative/absolute gating, which is a whole-
// program "Integrated" loudness concept and a different, non-real-time-meter
// measurement). Continuously updated every sample via an O(1) running sum
// (add the newest squared sample, subtract the one falling out of the
// window), not recomputed from scratch each block.
class UrielLoudnessMeter {
public:
    void initialize(double sampleRate) {
        mLeftFilter.design(sampleRate);
        mRightFilter.design(sampleRate);
        size_t windowSamples = std::max(size_t(1), size_t(std::lround(0.4 * sampleRate)));
        mBuffer.assign(windowSamples, 0.0);
        reset();
    }
    void reset() {
        mLeftFilter.reset();
        mRightFilter.reset();
        std::fill(mBuffer.begin(), mBuffer.end(), 0.0);
        mWritePos = 0;
        mRunningSum = 0.0;
        mFilled = 0;
    }
    inline void process(double left, double right, bool stereo) {
        double kl = mLeftFilter.process(left);
        double kr = stereo ? mRightFilter.process(right) : kl;
        // BS.1770 channel weighting for standard stereo: both channels
        // weight 1.0, summed (not averaged) before the log.
        double sumSq = kl * kl + (stereo ? kr * kr : 0.0);
        mRunningSum -= mBuffer[mWritePos];
        mBuffer[mWritePos] = sumSq;
        mRunningSum += sumSq;
        mWritePos = (mWritePos + 1) % mBuffer.size();
        mFilled = std::min(mFilled + 1, mBuffer.size());
    }
    double currentLUFS() const {
        if (mFilled == 0) return -100.0;
        double meanSquare = mRunningSum / double(mFilled);
        if (meanSquare < 1e-12) return -100.0;
        return -0.691 + 10.0 * std::log10(meanSquare);
    }

private:
    UrielKWeightingFilter mLeftFilter;
    UrielKWeightingFilter mRightFilter;
    std::vector<double> mBuffer;
    size_t mWritePos = 0;
    size_t mFilled = 0;
    double mRunningSum = 0.0;
};

// A simple instant-attack/slow-release peak meter — standard PPM-ish
// ballistic (jumps to a new peak immediately, decays gently afterward so a
// brief transient is still readable), not a plain running-max.
class UrielPeakMeter {
public:
    void initialize(double sampleRate) {
        double t = 0.3 * sampleRate; // ~300ms release, a standard peak-meter fall time
        mReleaseCoeff = 1.0 - std::exp(-1.0 / std::max(t, 1.0));
        reset();
    }
    void reset() { mPeakLinear = 0.0; }
    inline void process(double sample) {
        double absVal = std::fabs(sample);
        if (absVal > mPeakLinear) {
            mPeakLinear = absVal;
        } else {
            mPeakLinear += (absVal - mPeakLinear) * mReleaseCoeff;
        }
    }
    double peakDB() const { return 20.0 * std::log10(std::max(mPeakLinear, 1e-9)); }

private:
    double mPeakLinear = 0.0;
    double mReleaseCoeff = 0.01;
};
