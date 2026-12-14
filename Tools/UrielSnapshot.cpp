#include <juce_audio_formats/juce_audio_formats.h>
#include "PluginProcessor.h"
#include "PluginEditor.h"

// Plays an audio file through Uriel and renders its window: one PNG, or with --frames a 30 fps frame folder plus the processed audio.
// UrielSnapshot <out.png|outDir> <audio> [preset|state.bin] [uiMode] [width height] [--frames] [--bypass]
int main (int argc, char* argv[])
{
    if (argc < 3) { std::printf ("Usage: UrielSnapshot <out.png|outDir> <audio> [preset|state.bin] [uiMode] [width height] [--frames] [--bypass]\n"); return 2; }
    juce::ScopedJuceInitialiser_GUI juceInit;
    juce::StringArray args; for (int i = 1; i < argc; ++i) args.add (argv[i]);
    const bool frames = args.contains ("--frames"); args.removeString ("--frames");
    const bool bypass = args.contains ("--bypass"); args.removeString ("--bypass");
    const juce::String presetArg = args.size() > 2 ? args[2] : "0";
    const int uiMode = args.size() > 3 ? args[3].getIntValue() : 0;
    const int w = args.size() > 5 ? args[4].getIntValue() : 960;
    const int h = args.size() > 5 ? args[5].getIntValue() : 540;

    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (juce::File (args[1])));
    if (reader == nullptr) { std::printf ("Cannot read %s\n", args[1].toRawUTF8()); return 1; }
    const double sr = reader->sampleRate;
    const int fps = 30, hop = (int) std::round (sr / fps), blockSize = 490;

    UrielAudioProcessor proc;
    proc.setPlayConfigDetails (2, 2, sr, blockSize);
    proc.prepareToPlay (sr, blockSize);
    const juce::File stateFile (presetArg);
    if (stateFile.existsAsFile())
    {
        juce::MemoryBlock mb; stateFile.loadFileAsData (mb);
        proc.setStateInformation (mb.getData(), (int) mb.getSize());
    }
    else proc.loadFactoryPreset (presetArg.getIntValue());
    proc.setUiMode (uiMode);
    if (bypass) if (auto* p = proc.getBypassParameter()) p->setValueNotifyingHost (1.0f);

    UrielAudioProcessorEditor editor (proc);
    if (! stateFile.existsAsFile()) editor.snapshotPreset (presetArg.getIntValue());
    editor.setSize (w, h);

    const juce::File outDir (args[0]);
    if (frames) outDir.createDirectory();
    auto save = [&] (const juce::File& f)
    {
        const auto img = editor.createComponentSnapshot (editor.getLocalBounds(), true, 2.0f);
        f.deleteFile(); juce::FileOutputStream fo (f); juce::PNGImageFormat().writeImageToStream (img, fo);
    };

    juce::AudioBuffer<float> buf (2, hop);
    juce::MidiBuffer midi;
    const juce::int64 total = frames ? reader->lengthInSamples : juce::jmin (reader->lengthInSamples, (juce::int64) (sr * 12.0));
    int frame = 0;
    juce::AudioBuffer<float> rendered (2, (int) total + hop);
    for (juce::int64 pos = 0; pos < total; pos += hop, ++frame)
    {
        buf.clear();
        reader->read (&buf, 0, hop, pos, true, true);
        for (int s = 0; s < hop; s += blockSize)
        {
            const int n = juce::jmin (blockSize, hop - s);
            juce::AudioBuffer<float> sub (buf.getArrayOfWritePointers(), 2, s, n);
            proc.processBlock (sub, midi);
        }
        for (int c = 0; c < 2; ++c) rendered.copyFrom (c, (int) pos, buf, c, 0, (int) juce::jmin ((juce::int64) hop, total - pos));
        editor.snapshotAdvance (2);
        if (frames) save (outDir.getChildFile (juce::String::formatted ("f%05d.png", frame)));
    }
    if (! frames) save (outDir);
    else
    {
        rendered.setSize (2, (int) total, true);
        juce::WavAudioFormat wav;
        if (auto* os = outDir.getChildFile ("audio.wav").createOutputStream().release())
            if (std::unique_ptr<juce::AudioFormatWriter> wr { wav.createWriterFor (os, sr, 2, 24, {}, 0) })
                wr->writeFromAudioSampleBuffer (rendered, 0, rendered.getNumSamples());
    }
    return 0;
}
