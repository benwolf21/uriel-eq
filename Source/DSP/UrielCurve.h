//
//  UrielCurve.h
//  UrielJUCE
//
//  Frequency-response evaluation for the editor's EQ curve. It runs a unit
//  impulse through the EXACT kernel filter code (makeSVFCoeffs / processSVF /
//  the one-pole path / the Butterworth cascade) and takes the DTFT of the
//  resulting impulse response at the display frequencies, so the drawn curve
//  is guaranteed to match what is actually heard — the same "simulate through
//  the real filter, don't re-derive the transfer function" discipline the
//  original Metal renderer used. Header-only and JUCE-free.
//

#pragma once

#include "UrielKernel.h"

#include <array>
#include <cmath>
#include <vector>

// Fills `outDb` (resized to freqs.size()) with one band's magnitude response in
// dB at each frequency. For cut bands it reproduces the kernel's slope choice
// (one-pole 6 dB/oct or a 1-4 stage Butterworth cascade); every other type is a
// single SVF stage, exactly as the kernel processes it.
inline void urielBandResponseDb (int typeRaw, double freq, double gainDb, double q,
                                 int slopeRaw, double sr,
                                 const std::vector<double>& freqs, std::vector<float>& outDb)
{
    const auto type  = (UrielFilterType)  typeRaw;
    const auto slope = (UrielFilterSlope) slopeRaw;
    const bool isCut = (type == UrielFilterType::lowCut || type == UrielFilterType::highCut);

    std::array<UrielSVFCoeffs, kUrielMaxSlopeStages> coeffs {};
    std::array<UrielSVFState,  kUrielMaxSlopeStages> st {};
    UrielOnePoleCoeffs opc {};
    UrielOnePoleState  ops {};
    int stages = 1;
    bool onePole = false;

    if (isCut && urielIsOnePoleSlope (slope))
    {
        opc = makeOnePoleCoeffs (freq, sr);
        onePole = true;
        stages = 0;
    }
    else if (isCut)
    {
        stages = urielSlopeStageCount (slope);
        for (int s = 0; s < stages; ++s)
            coeffs[(size_t) s] = makeSVFCoeffs (type, freq, urielButterworthStageQ (s, stages, q), gainDb, sr);
    }
    else
    {
        stages = 1;
        coeffs[0] = makeSVFCoeffs (type, freq, q, gainDb, sr);
    }

    // Impulse response through the exact per-band chain.
    constexpr int N = 2048;
    std::array<double, N> h {};
    for (int n = 0; n < N; ++n)
    {
        double x = (n == 0) ? 1.0 : 0.0;
        double y;
        if (onePole)
            y = (type == UrielFilterType::lowCut) ? processOnePoleHighpass (x, ops, opc)
                                                  : processOnePoleLowpass  (x, ops, opc);
        else
        {
            y = x;
            for (int s = 0; s < stages; ++s)
                y = processSVF (y, st[(size_t) s], coeffs[(size_t) s]);
        }
        h[(size_t) n] = y;
    }

    // DTFT at each display frequency via a running phasor (no per-sample trig).
    outDb.resize (freqs.size());
    for (size_t i = 0; i < freqs.size(); ++i)
    {
        const double w = 2.0 * M_PI * freqs[i] / sr;
        const double wc = std::cos (w), ws = -std::sin (w);   // e^{-jw}
        double pr = 1.0, pi = 0.0;                            // e^{-jw*0}
        double re = 0.0, im = 0.0;
        for (int n = 0; n < N; ++n)
        {
            re += h[(size_t) n] * pr;
            im += h[(size_t) n] * pi;
            const double npr = pr * wc - pi * ws;
            const double npi = pr * ws + pi * wc;
            pr = npr; pi = npi;
        }
        const double mag = std::sqrt (re * re + im * im);
        outDb[i] = (float) (20.0 * std::log10 (std::max (mag, 1e-9)));
    }
}
