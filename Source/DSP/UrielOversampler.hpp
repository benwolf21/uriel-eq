//
//  UrielOversampler.hpp
//  UrielAU
//
//  Created by Wolf on 7/15/26.
//
//  Oversampling (0-4 cascaded 2x half-band stages = Off/2x/4x/8x/16x, user-
//  selectable — Phase 11 of the v2 roadmap) around a nonlinear saturation
//  stage, so the harmonics the saturator generates above the original
//  Nyquist get suppressed before they can alias back down as audible
//  garbage, instead of running the nonlinearity at the original rate and
//  hoping the aliasing is inaudible. Higher depths trade more latency/CPU
//  for more suppression headroom; deliberately not a continuous 0-100 knob
//  like the other controls, since only these 5 discrete depths are
//  meaningful (see the "Oversampling" AUParameter, .indexed units).
//
//  This project's oversampling started as a fixed 2-stage (4x) design,
//  numerically verified with a standalone simulation before being written:
//  a 63-tap half-band Blackman-windowed FIR, cascaded twice, measured flat
//  to within ~0.1dB up to 18kHz and ~1.1dB at 20kHz even at the lowest
//  supported sample rate (44100Hz — the tightest case). With saturation
//  engaged, a 3rd-harmonic aliasing product that reads ~-11dBc unfiltered
//  dropped to ~-85dBc with the 4x oversampling — ~74dB of measured alias
//  suppression. Round-trip group delay measured via impulse response:
//  46.5 samples at the base rate (a half-sample delay is expected — a
//  linear-phase FIR's own group delay, referred back through a decimation
//  stage, doesn't have to land on a whole sample), rounding to 47.
//
//  Generalizing to variable depth: each of the 2*stages half-band FIRs
//  still contributes its own (kUrielHalfBandTaps-1)/2 = 31-sample delay,
//  divided by the rate it actually runs at (2^level, level counted
//  outermost=1 to innermost=stages) — i.e. total round-trip latency =
//  2 * sum(31/2^i, i=1...stages). This closed form reproduces the original
//  hand-measured 46.5-sample figure exactly at stages=2 (2*(31/2+31/4) =
//  46.5), which is what justified generalizing the same formula to every
//  other depth instead of re-deriving from scratch — then the
//  generalization itself was re-measured via real impulse-response tests
//  (UrielOversamplerTests.swift), not just trusted from the formula alone.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

static const int kUrielHalfBandTaps = 63;

// Maximum selectable oversampling depth (4 = 16x). Small and fixed at
// compile time regardless of sample rate (unlike e.g. UrielMeters.hpp's
// LUFS window), so plain std::array below, no heap allocation needed.
static constexpr int kUrielOversamplerMaxStages = 4;

// Round-trip group delay in samples (at the base rate) for each supported
// stage count — index 0=Off/1x (no filtering at all, genuinely zero added
// latency) through 4=16x. See the file header for the closed-form
// derivation; cross-checked against real impulse-response measurements in
// UrielOversamplerTests.swift before being trusted.
static constexpr int kUrielOversamplerLatencyForStages[kUrielOversamplerMaxStages + 1] = {
    0, 31, 47, 54, 58
};
static constexpr int kUrielOversamplerMaxLatencySamples = 58;

static inline int urielOversamplerLatencyForStages(int stages) {
    int clamped = std::clamp(stages, 0, kUrielOversamplerMaxStages);
    return kUrielOversamplerLatencyForStages[clamped];
}

// One half-band lowpass FIR (cutoff at exactly a quarter of the rate it
// runs at) — the shared building block for both the interpolation
// (upsampling) and decimation (downsampling) stages below. Coefficients
// come from the windowed-sinc formula, not a hardcoded table, so the tap
// count can be tuned without hand-recomputing anything.
class UrielHalfBandFIR {
public:
    // gain: 2.0 for an upsampling (interpolation) stage — compensates the
    // average-power loss from zero-stuffing; 1.0 for a downsampling
    // (anti-alias/decimation) stage, which doesn't need that compensation.
    void design(double gain) {
        const int M = (kUrielHalfBandTaps - 1) / 2;
        for (int n = 0; n < kUrielHalfBandTaps; ++n) {
            int k = n - M;
            double ideal;
            if (k == 0) {
                ideal = 0.5; // unity DC gain overall — verified via measurement, not assumed
            } else if (k % 2 == 0) {
                ideal = 0.0; // the defining half-band property
            } else {
                ideal = std::sin(M_PI * k / 2.0) / (M_PI * k);
            }
            double w = 0.42 - 0.5 * std::cos(2.0 * M_PI * n / (kUrielHalfBandTaps - 1))
                             + 0.08 * std::cos(4.0 * M_PI * n / (kUrielHalfBandTaps - 1));
            h[n] = ideal * w * gain;
        }
        reset();
    }

    void reset() {
        z.fill(0.0);
        writePos = 0;
    }

    // Direct-form FIR (not the fully skip-the-zero-taps polyphase
    // decomposition) — a deliberate correctness-first simplification: about
    // half these multiplies are by an exact zero, which costs a trivial
    // amount of CPU at audio block rates and isn't worth the extra
    // indexing complexity of a true polyphase structure unless profiling
    // ever shows otherwise.
    inline double process(double x) {
        z[writePos] = x;
        double acc = 0.0;
        int idx = writePos;
        for (int n = 0; n < kUrielHalfBandTaps; ++n) {
            acc += h[n] * z[idx];
            idx = (idx == 0) ? (kUrielHalfBandTaps - 1) : (idx - 1);
        }
        writePos = (writePos + 1) % kUrielHalfBandTaps;
        return acc;
    }

private:
    std::array<double, kUrielHalfBandTaps> h{};
    std::array<double, kUrielHalfBandTaps> z{};
    int writePos = 0;
};

// Asymmetric tanh waveshaper — the negative half saturates slightly more
// gently than the positive half (0.85x the drive), which introduces
// even-order harmonics on top of tanh's usual odd-order ones. Chosen over
// a plain symmetric tanh by measurement, not by which formula "looks more
// analog": both curves measured almost identical overall THD% and odd
// harmonic (3rd/5th) levels at the same drive, but the symmetric curve's
// 2nd/4th harmonics sat at the numeric noise floor (a purely odd function
// can't produce them), while the asymmetric curve showed a real, deliberate
// ~-40dBc 2nd harmonic at moderate drive. Both halves are normalized so
// input=+-1 (full scale) maps to output=+-1 — drive reshapes the curve, it
// doesn't change overall level, so it can't get confounded with loudness.
static inline double urielSaturate(double x, double driveK) {
    double k = std::max(driveK, 0.05);
    if (x >= 0.0) {
        return std::tanh(k * x) / std::tanh(k);
    } else {
        double kNeg = k * 0.85;
        return std::tanh(kNeg * x) / std::tanh(kNeg);
    }
}

// A delay line whose EFFECTIVE length is runtime-configurable (one length
// per oversampling depth) up to kUrielOversamplerMaxLatencySamples — used
// both inside UrielOversampledSaturator's own bypass path and, in the
// kernel, to keep the plugin's "dry" reference signal time-aligned with the
// (always effectively delayed, even when Drive is off) wet signal at the
// final Mix blend. Combining two otherwise-identical copies of a signal at
// a mismatched sample offset is exactly how you build a comb filter by
// accident; this exists so that never happens, at any depth.
//
// setLength() always resets — changing length mid-playback (i.e. the user
// changes the Oversampling depth) reinterprets what "47 samples ago" even
// means, so there's no sensible way to preserve old history at a new
// modulus. A depth change is a rare, deliberate settings choice (not
// something continuously automated like Drive or Mix), so a brief reset
// transient here is the honest tradeoff — the same "instant structural
// change" treatment already used for a manual band's filter TYPE change
// (see setManualBand's "snap on first placement" comment) and Phase 10's
// slope changes, rather than inventing a seamless crossfade this roadmap
// item never asked for.
class UrielDelayLine {
public:
    // length=0 (Off/1x's latency) is a real, distinct case, not clamped up
    // to 1 — a modulus-based ring buffer can't represent "zero samples of
    // delay" (even a 1-slot buffer adds exactly one sample), so it's
    // special-cased in process() below as pure passthrough instead.
    void setLength(int length) {
        mLength = std::clamp(length, 0, kUrielOversamplerMaxLatencySamples);
        reset();
    }

    void reset() {
        z.fill(0.0);
        pos = 0;
    }

    inline double process(double x) {
        if (mLength <= 0) return x;
        double y = z[pos];
        z[pos] = x;
        pos = (pos + 1) % mLength;
        return y;
    }

private:
    std::array<double, kUrielOversamplerMaxLatencySamples> z{};
    int pos = 0;
    int mLength = kUrielOversamplerMaxLatencySamples;
};

// Ties one channel's oversampled saturation pass together (depth 0-4, i.e.
// Off/2x/4x/8x/16x — see kUrielOversamplerMaxStages), plus a matched-length
// plain delay line for when the caller wants to skip the actual
// oversampling+saturation work entirely (Drive ~0) — so bypassing costs
// almost nothing but still lines up in time with the engaged path, and
// toggling Drive during playback never introduces a timing jump. See
// UrielDelayLine's own comment above for why changing the DEPTH itself
// (a separate thing from toggling Drive) resets rather than crossfades.
class UrielOversampledSaturator {
public:
    void initialize(int stages) {
        for (auto &f : mUp) f.design(2.0);
        for (auto &f : mDown) f.design(1.0);
        setStages(stages);
    }

    void setStages(int stages) {
        mStages = std::clamp(stages, 0, kUrielOversamplerMaxStages);
        mDryDelay.setLength(urielOversamplerLatencyForStages(mStages));
        reset();
    }
    int stages() const { return mStages; }
    int latencySamples() const { return urielOversamplerLatencyForStages(mStages); }

    void reset() {
        for (auto &f : mUp) f.reset();
        for (auto &f : mDown) f.reset();
        mDryDelay.reset();
    }

    // engage=false takes the cheap matched-delay bypass path (no filtering,
    // no saturation at all) — used once the Drive parameter has smoothed
    // down to effectively zero, so the feature costs nothing when unused
    // and is exactly transparent (a pure delay), not just "very subtle."
    inline double process(double x, double driveK, bool engage) {
        double delayed = mDryDelay.process(x);
        if (!engage) return delayed;
        return processLevel(0, x, driveK);
    }

private:
    // Recursively upsamples one more level, recurses to saturate at the
    // deepest active level (level == mStages, i.e. mStages==0/"Off" means
    // saturate immediately with no filtering at all), then decimates back
    // down — a direct generalization of the original hand-unrolled 4x
    // (2-level) structure: level 0's up/down filters are what used to be
    // named up1/down1 (outermost, running at 2x), level 1's are up2/down2
    // (innermost for the 4x case, running at 4x), and so on for the two
    // new deeper levels 8x/16x introduce.
    inline double processLevel(int level, double x, double driveK) {
        if (level == mStages) {
            return urielSaturate(x, driveK);
        }
        double a = mUp[level].process(x);
        double b = mUp[level].process(0.0);
        double ra = processLevel(level + 1, a, driveK);
        double rb = processLevel(level + 1, b, driveK);
        double da = mDown[level].process(ra);
        mDown[level].process(rb);
        return da;
    }

    int mStages = 2; // 4x — this project's only depth before Phase 11 existed
    std::array<UrielHalfBandFIR, kUrielOversamplerMaxStages> mUp;
    std::array<UrielHalfBandFIR, kUrielOversamplerMaxStages> mDown;
    UrielDelayLine mDryDelay;
};
