#include "PluginProcessor.h"
#include "DSP/UrielCurve.h"

// Checks that a band switched off with its power button stops changing the sound, in normal and LINEAR (spectral) mode.
// Plays a 1 kHz tone through a +12 dB bell at 1 kHz: with the band on the tone must get louder, with it off it must come out unchanged.

static double levelDb (UrielAudioProcessor& proc, double sr, int block)
{
    juce::AudioBuffer<float> buf (2, block);
    juce::MidiBuffer midi;
    double phase = 0.0, sum = 0.0;
    long count = 0;
    const int blocks = (int) (sr * 2.0) / block;
    for (int n = 0; n < blocks; ++n)
    {
        for (int s = 0; s < block; ++s)
        {
            const float v = 0.1f * (float) std::sin (phase);
            phase += 2.0 * juce::MathConstants<double>::pi * 1000.0 / sr;
            buf.setSample (0, s, v); buf.setSample (1, s, v);
        }
        proc.processBlock (buf, midi);
        if (n >= blocks / 2)
            for (int s = 0; s < block; ++s) { const double v = buf.getSample (0, s); sum += v * v; ++count; }
    }
    return 20.0 * std::log10 (std::sqrt (sum / (double) count) / (0.1 / std::sqrt (2.0)));
}

static double run (bool linear, bool enabled)
{
    const double sr = 48000.0; const int block = 512;
    UrielAudioProcessor proc;
    proc.setPlayConfigDetails (2, 2, sr, block);
    proc.prepareToPlay (sr, block);
    proc.loadFactoryPreset (0);
    if (auto* p = proc.apvts.getParameter ("spectral")) p->setValueNotifyingHost (linear ? 1.0f : 0.0f);
    UrielAudioProcessor::Band b;
    b.active = true; b.freq = 1000.0f; b.gainDb = 12.0f; b.q = 1.0f;
    const int slot = proc.addBand (b);
    b.enabled = enabled;
    proc.setBand (slot, b);
    return levelDb (proc, sr, block);
}

// The host compensates for the declared latency even when the EQ is bypassed.
// Give each channel a distinct, repeatable signal so a swap or one-sample slip fails.
static bool checkBypass (double rate, bool linear, int maxBlock)
{
    UrielAudioProcessor proc;
    proc.setPlayConfigDetails (2, 2, rate, maxBlock);
    auto* mode = proc.apvts.getParameter ("spectral");
    auto* bypass = proc.apvts.getParameter ("bypass");
    if (! mode || ! bypass) { std::puts ("missing parameters"); return false; }
    mode->setValueNotifyingHost (linear ? 1.0f : 0.0f);
    bypass->setValueNotifyingHost (1.0f);
    proc.prepareToPlay (rate, maxBlock);
    const int delay = proc.getLatencySamples();
    const int frames = 2 * 65536 + 691;
    juce::AudioBuffer<float> source (2, frames + delay);
    source.clear();
    juce::Random random (457);
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < frames; ++i)
            source.setSample (ch, i, random.nextFloat() - 0.5f);

    juce::MidiBuffer midi;
    int offset = 0;
    for (int n = 0; offset < source.getNumSamples(); ++n)
    {
        const int sizes[] = { maxBlock, 31, 257, 1 };
        const int len = std::min ({ sizes[n % 4], maxBlock, source.getNumSamples() - offset });
        juce::AudioBuffer<float> block (2, len);
        for (int ch = 0; ch < 2; ++ch)
            block.copyFrom (ch, 0, source, ch, offset, len);
        proc.processBlock (block, midi);
        if (proc.getLatencySamples() != delay) { std::printf ("latency changed from %d to %d\n", delay, proc.getLatencySamples()); return false; }
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < len; ++i)
            {
                const int index = offset + i - delay;
                const float expected = index < 0 ? 0.0f : source.getSample (ch, index);
                if (block.getSample (ch, i) != expected)
                {
                    std::printf ("FAIL at %.0f Hz, linear=%d, block=%d, latency=%d, channel=%d, sample=%d\n",
                                 rate, int (linear), len, delay, ch, offset + i);
                    return false;
                }
            }
        offset += len;
    }
    proc.releaseResources();
    std::printf ("Bypass %.0f Hz, linear=%d, max block=%d, %d samples of latency verified\n",
                 rate, int (linear), maxBlock, delay);
    return true;
}

static std::vector<float> displayDb (UrielAudioProcessor& proc, const std::vector<double>& hz, double sr)
{
    std::vector<float> db (hz.size()), band;
    for (int i = 0; i < UrielAudioProcessor::kMaxBands; ++i)
    {
        const auto& b = proc.getBand (i);
        if (! b.active || ! b.enabled) continue;
        urielBandResponseDb (b.type, b.freq, b.gainDb, b.q, b.slope, sr, hz, band);
        for (size_t j = 0; j < db.size(); ++j) db[j] += band[j];
    }
    return db;
}

// The same Hann window is used on analysis and synthesis. A sinusoid's
// steady-state gain is a weighted mean of nearby linear gains, with weights
// equal to squared window magnitudes. Evaluate directly without the STFT or
// its 200-point interpolation. Include negative bins near DC.
static double windowedDb (UrielAudioProcessor& proc, double hz, double sr)
{
    constexpr int size = UrielSpectralEQ::fftSize;
    constexpr double tau = juce::MathConstants<double>::twoPi;
    const double bin = hz * size / sr;
    const int centre = (int) std::round (bin);
    std::vector<double> frequencies, weights;
    for (int k = centre - 8; k <= centre + 8; ++k)
    {
        frequencies.push_back (std::max (20.0, std::abs (k) * sr / size));
        double re = 0, im = 0;
        for (int n = 0; n < size; ++n)
        {
            const double angle = tau * n / size;
            const double w = 0.5 * (1 - std::cos (angle));
            re += w * std::cos ((bin - k) * angle);
            im += w * std::sin ((bin - k) * angle);
        }
        weights.push_back (re * re + im * im);
    }
    const auto db = displayDb (proc, frequencies, sr);
    double weighted = 0, total = 0;
    for (size_t j = 0; j < db.size(); ++j)
    {
        weighted += weights[j] * std::pow (10.0, db[j] / 20.0);
        total += weights[j];
    }
    return 20 * std::log10 (weighted / total);
}

// Measure the static Vocal Air bands independently of the editor's impulse
// calculation. Integer frequencies complete whole cycles in the analysis window.
static bool checkCurve (bool linear)
{
    constexpr int sr = 48000, block = 256;
    constexpr double amplitude = 0.005;
    const std::vector<double> hz { 50, 90, 150, 300, 600, 1000, 2500, 5000, 8000, 11000, 15000 };
    const size_t count = hz.size();
    std::vector<double> inPhase (count), quadrature (count);

    UrielAudioProcessor proc;
    proc.setPlayConfigDetails (2, 2, sr, block);
    proc.loadFactoryPreset (1);
    proc.apvts.getParameter ("clarity")->setValueNotifyingHost (0);
    proc.apvts.getParameter ("resonance")->setValueNotifyingHost (0);
    proc.apvts.getParameter ("spectral")->setValueNotifyingHost (linear ? 1.0f : 0.0f);
    proc.prepareToPlay (sr, block);
    const auto expected = displayDb (proc, hz, sr);
    // Avoid a vacuous pass if the preset has become flat or is no longer Vocal Air.
    if (! (expected.front() < -15 && expected.back() > 2))
    {
        std::puts ("FAIL: expected Vocal Air low cut and high shelf");
        return false;
    }

    juce::MidiBuffer midi;
    juce::AudioBuffer<float> buf (2, block);
    const auto phase = [&] (size_t k, int sample) {
        return juce::MathConstants<double>::twoPi * hz[k] * sample / sr;
    };
    for (int start = 0; start < 2 * sr; start += block)
    {
        for (int s = 0; s < block; ++s)
        {
            double v = 0;
            for (size_t k = 0; k < count; ++k) v += amplitude * std::sin (phase (k, start + s));
            for (int ch = 0; ch < 2; ++ch) buf.setSample (ch, s, (float) v);
        }
        proc.processBlock (buf, midi);
        for (int s = 0; s < block; ++s)
        {
            if (start + s < sr) continue;
            const double v = buf.getSample (0, s);
            for (size_t k = 0; k < count; ++k)
            {
                inPhase[k] += v * std::sin (phase (k, start + s));
                quadrature[k] += v * std::cos (phase (k, start + s));
            }
        }
    }
    bool ok = true;
    for (size_t k = 0; k < count; ++k)
    {
        const double gain = 2 * std::hypot (inPhase[k], quadrature[k]) / (sr * amplitude);
        const double measured = 20 * std::log10 (gain);
        const double predicted = linear ? windowedDb (proc, hz[k], sr) : expected[k];
        const double error = measured - predicted;
        std::printf ("curve %s %.0f Hz display %+.3f predicted %+.3f measured %+.3f error %+.3f dB\n",
                     linear ? "linear" : "normal", hz[k], expected[k], predicted, measured, error);
        if (! std::isfinite (error) || std::abs (error) > 0.05) ok = false;
    }
    proc.releaseResources();
    return ok;
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    int failures = 0;
    for (const bool linear : { false, true })
    {
        if (! checkCurve (linear)) ++failures;
        for (double rate : { 44100.0, 48000.0, 96000.0 })
            if (! checkBypass (rate, linear, 512)) ++failures;
        if (! checkBypass (48000.0, linear, 65536)) ++failures;
        const double on = run (linear, true), off = run (linear, false);
        const char* mode = linear ? "LINEAR" : "normal";
        const bool boosts = on > 10.0, clean = std::abs (off) < 0.5;
        std::printf ("%s mode: band on %+.2f dB (%s), band off %+.2f dB (%s)\n", mode, on, boosts ? "ok" : "FAIL", off, clean ? "ok" : "FAIL");
        failures += (boosts ? 0 : 1) + (clean ? 0 : 1);
    }
    std::printf (failures == 0 ? "all band tests passed\n" : "%d band tests failed\n", failures);
    return failures == 0 ? 0 : 1;
}
