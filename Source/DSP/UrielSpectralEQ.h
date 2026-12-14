//
//  UrielSpectralEQ.h
//  UrielJUCE
//
//  A linear-phase SPECTRAL EQ: instead of the time-domain SVF bands, it renders
//  the EQ curve directly in the frequency domain via an STFT (windowed FFT +
//  overlap-add). Each FFT bin is scaled by the curve's gain at that frequency,
//  preserving each bin's phase. Windowing spreads a tone across neighboring
//  bins, so a steep cut can differ from the static curve at that frequency.
//  See the Vocal Air measurements in Tools/UrielBandTests.cpp. The host
//  compensates for one FFT frame of reported latency.
//
//  Hann analysis + synthesis window at 4x overlap (COLA: sum of Hann^2 = 1.5),
//  so unity gains reconstruct the input exactly (verified by a null test). Uses
//  JUCE's FFT (this file, unlike the ported kernel, is JUCE-aware and lives in
//  the processor, not the real-time kernel header).
//

#pragma once

#include <juce_dsp/juce_dsp.h>

#include <array>
#include <cstring>

class UrielSpectralEQ
{
public:
    static constexpr int fftOrder = 11;
    static constexpr int fftSize  = 1 << fftOrder;      // 2048
    static constexpr int numBins  = fftSize / 2 + 1;    // 1025
    static constexpr int overlap  = 4;
    static constexpr int hopSize  = fftSize / overlap;  // 512

    UrielSpectralEQ()
    {
        for (int i = 0; i < fftSize; ++i)
            window[(size_t) i] = 0.5f * (1.0f - std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) fftSize));
        gains.fill (1.0f);
        gainsPending.fill (1.0f);
        normScale = 1.0f / 1.5f;                          // Hann^2 @ 4x overlap
        reset();
    }

    void reset()
    {
        workspace.fill (0.0f);
        outputAccum.fill (0.0f);
        inputFifo.fill (0.0f);
        outputFifo.fill (0.0f);
        fifoIndex = 0;
    }

    int latencySamples() const { return fftSize; }

    // Message thread: hand over a new gain-per-bin curve (linear, not dB).
    void setGains (const std::array<float, numBins>& g)
    {
        const juce::SpinLock::ScopedLockType lock (gainLock);
        gainsPending = g;
        havePending = true;
    }

    void process (float* data, int numSamples)
    {
        for (int n = 0; n < numSamples; ++n)
            data[n] = processSample (data[n]);
    }

private:
    float processSample (float x)
    {
        inputFifo[(size_t) fifoIndex] = x;
        const float out = outputFifo[(size_t) fifoIndex];
        if (++fifoIndex >= hopSize) { fifoIndex = 0; processFrame(); }
        return out;
    }

    void processFrame()
    {
        {
            const juce::SpinLock::ScopedTryLockType lock (gainLock);
            if (lock.isLocked() && havePending) { gains = gainsPending; havePending = false; }
        }

        // Slide the analysis window: drop the oldest hop, append the newest.
        std::memmove (workspace.data(), workspace.data() + hopSize, (size_t) (fftSize - hopSize) * sizeof (float));
        std::memcpy  (workspace.data() + (fftSize - hopSize), inputFifo.data(), (size_t) hopSize * sizeof (float));

        for (int i = 0; i < fftSize; ++i) fftData[(size_t) i] = workspace[(size_t) i] * window[(size_t) i];
        std::fill (fftData.begin() + fftSize, fftData.end(), 0.0f);

        fft.performRealOnlyForwardTransform (fftData.data());

        // Scale every complex bin by its frequency's gain (symmetric across the
        // conjugate mirror so the inverse stays real).
        for (int k = 0; k < fftSize; ++k)
        {
            const int fi = (k <= fftSize / 2) ? k : (fftSize - k);
            const float gk = gains[(size_t) fi];
            fftData[(size_t) (2 * k)]     *= gk;
            fftData[(size_t) (2 * k + 1)] *= gk;
        }

        fft.performRealOnlyInverseTransform (fftData.data());

        for (int i = 0; i < fftSize; ++i)
            outputAccum[(size_t) i] += fftData[(size_t) i] * window[(size_t) i] * normScale;

        std::memcpy (outputFifo.data(), outputAccum.data(), (size_t) hopSize * sizeof (float));
        std::memmove (outputAccum.data(), outputAccum.data() + hopSize, (size_t) (fftSize - hopSize) * sizeof (float));
        std::fill (outputAccum.end() - hopSize, outputAccum.end(), 0.0f);
    }

    juce::dsp::FFT fft { fftOrder };
    std::array<float, fftSize>     window;
    std::array<float, fftSize>     workspace;
    std::array<float, fftSize>     outputAccum;
    std::array<float, hopSize>     inputFifo;
    std::array<float, hopSize>     outputFifo;
    std::array<float, 2 * fftSize> fftData;
    int   fifoIndex = 0;
    float normScale = 1.0f;

    std::array<float, numBins> gains;
    std::array<float, numBins> gainsPending;
    bool havePending = false;
    juce::SpinLock gainLock;
};
