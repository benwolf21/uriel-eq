#include <juce_audio_formats/juce_audio_formats.h>
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <filesystem>

namespace
{
int fail (const char* message)
{
    std::fprintf (stderr, "UrielSnapshot: %s\n", message);
    return 1;
}

// The temporary file sits beside its target. Linking the completed output
// cannot replace a file that appeared between preflight and publication.
bool publish (const juce::TemporaryFile& temp)
{
    std::error_code error;
    std::filesystem::create_hard_link (temp.getFile().getFullPathName().toStdString(),
                                      temp.getTargetFile().getFullPathName().toStdString(), error);
    return ! error;
}

bool writeImage (const juce::Image& image, const juce::File& target)
{
    juce::TemporaryFile temp (target);
    {
        juce::FileOutputStream stream (temp.getFile());
        if (! stream.openedOk() || ! juce::PNGImageFormat().writeImageToStream (image, stream))
            return false;
        stream.flush();
        if (stream.getStatus().failed()) return false;
    }
    return publish (temp);
}
}

// Plays an audio file through Uriel and renders its window: one PNG, or with --frames a 30 fps frame folder plus the processed audio.
// UrielSnapshot <out.png|outDir> <audio> [preset|state.bin] [uiMode] [width height] [--frames] [--bypass]
int main (int argc, char* argv[])
{
    if (argc < 3) { std::printf ("Usage: UrielSnapshot <out.png|outDir> <audio> [preset|state.bin] [uiMode] [width height] [--frames] [--bypass]\n"); return 2; }
    juce::ScopedJuceInitialiser_GUI juceInit;
    juce::StringArray args; for (int i = 1; i < argc; ++i) args.add (argv[i]);
    const bool frames = args.contains ("--frames"); args.removeString ("--frames");
    const bool bypass = args.contains ("--bypass"); args.removeString ("--bypass");
    if (args.size() < 2 || args.size() == 5 || args.size() > 6)
        return fail ("Supply an output, an input and complete optional arguments.");
    const auto cwd = juce::File::getCurrentWorkingDirectory();
    const auto destination = cwd.getChildFile (args[0]);
    const juce::String presetArg = args.size() > 2 ? args[2] : "0";
    const int uiMode = args.size() > 3 ? args[3].getIntValue() : 0;
    const int w = args.size() > 5 ? args[4].getIntValue() : 960;
    const int h = args.size() > 5 ? args[5].getIntValue() : 540;

    if (w <= 0 || h <= 0 || (args.size() > 3 && args[3] != "0" && args[3] != "1")
        || (args.size() == 6 && (! args[4].containsOnly ("0123456789") || ! args[5].containsOnly ("0123456789"))))
        return fail ("Use positive dimensions and UI mode 0 or 1.");
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (cwd.getChildFile (args[1])));
    if (reader == nullptr) { std::printf ("Cannot read %s\n", args[1].toRawUTF8()); return 1; }
    const double sr = reader->sampleRate;
    if (reader->lengthInSamples <= 0 || ! std::isfinite (sr) || sr < 30 || sr > 768000)
        return fail ("The audio has no usable frames or sample rate.");
    const int fps = 30, hop = (int) std::round (sr / fps), blockSize = 490;

    const auto length = reader->lengthInSamples;
    const auto framePath = [&] (juce::int64 n)
    {
        return destination.getChildFile ("f" + juce::String (n).paddedLeft ('0', 5) + ".png");
    };
    const auto audioPath = destination.getChildFile ("audio.wav");
    if (frames)
    {
        if (destination.createDirectory().failed()) return fail ("Cannot create the frame folder.");
        if (audioPath.exists()) return fail ("audio.wav already exists. Choose a fresh frame folder.");
        for (juce::int64 i = 0; i <= (length - 1) / hop; ++i)
            if (framePath (i).exists()) return fail ("Frame already exists. Choose a fresh frame folder.");
    }
    else if (destination.exists()) return fail ("Output already exists. Choose a new PNG name.");

    UrielAudioProcessor proc;
    proc.setPlayConfigDetails (2, 2, sr, blockSize);
    proc.prepareToPlay (sr, blockSize);
    const auto stateFile = cwd.getChildFile (presetArg);
    const bool customState = args.size() > 2 && stateFile.existsAsFile();
    if (customState)
    {
        juce::MemoryBlock mb;
        if (! stateFile.loadFileAsData (mb) || mb.getSize() == 0 || mb.getSize() > std::numeric_limits<int>::max())
            return fail ("Could not read the state file.");
        proc.setStateInformation (mb.getData(), (int) mb.getSize());
    }
    else
    {
        if (! presetArg.containsOnly ("0123456789") || presetArg.isEmpty()
            || ! juce::isPositiveAndBelow (presetArg.getIntValue(), proc.getFactoryPresetNames().size()))
            return fail ("Choose a valid preset number or an existing state file.");
        proc.loadFactoryPreset (presetArg.getIntValue());
    }
    proc.setUiMode (uiMode);
    if (bypass) if (auto* p = proc.getBypassParameter()) p->setValueNotifyingHost (1.0f);

    UrielAudioProcessorEditor editor (proc);
    if (! customState) editor.snapshotPreset (presetArg.getIntValue());
    editor.setSize (w, h);

    juce::TemporaryFile tempAudio (audioPath);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer;
    if (frames)
    {
        std::unique_ptr<juce::OutputStream> stream = tempAudio.getFile().createOutputStream();
        if (! stream) return fail ("Cannot open the temporary WAV.");
        const auto options = juce::AudioFormatWriterOptions().withSampleRate (sr)
            .withNumChannels (2).withBitsPerSample (24);
        writer = wav.createWriterFor (stream, options);
        if (! writer) return fail ("Cannot create the WAV writer.");
    }

    juce::AudioBuffer<float> buf (2, hop);
    juce::MidiBuffer midi;
    const juce::int64 total = frames ? reader->lengthInSamples : juce::jmin (reader->lengthInSamples, (juce::int64) (sr * 12.0));
    juce::int64 frame = 0;
    for (juce::int64 pos = 0; pos < total; pos += hop, ++frame)
    {
        buf.clear();
        const int count = (int) juce::jmin ((juce::int64) hop, total - pos);
        if (! reader->read (&buf, 0, count, pos, true, true))
            return fail ("Could not read the input audio.");
        for (int s = 0; s < hop; s += blockSize)
        {
            const int n = juce::jmin (blockSize, hop - s);
            juce::AudioBuffer<float> sub (buf.getArrayOfWritePointers(), 2, s, n);
            proc.processBlock (sub, midi);
        }
        editor.snapshotAdvance (2);
        if (frames)
        {
            if (! writer->writeFromAudioSampleBuffer (buf, 0, count))
                return fail ("Cannot write the WAV samples.");
            if (! writeImage (editor.createComponentSnapshot (editor.getLocalBounds(), true, 2.0f), framePath (frame)))
                return fail ("Could not save a frame. Check available space and use a fresh folder.");
        }
    }
    if (! frames)
        return writeImage (editor.createComponentSnapshot (editor.getLocalBounds(), true, 2.0f), destination)
            ? 0 : fail ("Could not save the PNG. Check the destination and file name.");

    if (! writer->flush()) return fail ("Cannot finish the WAV.");
    writer.reset();
    std::unique_ptr<juce::AudioFormatReader> check (fm.createReaderFor (tempAudio.getFile()));
    if (! check || check->lengthInSamples != total || check->numChannels != 2
        || check->bitsPerSample != 24 || check->sampleRate != sr)
        return fail ("WAV verification failed.");
    check.reset();
    if (! publish (tempAudio)) return fail ("Could not publish audio.wav. Check the destination.");
    return 0;
}
