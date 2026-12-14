#include "PluginProcessor.h"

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

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    int failures = 0;
    for (const bool linear : { false, true })
    {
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
