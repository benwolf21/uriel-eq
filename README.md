<p align="center">
  <img src="docs/hero.png" alt="Uriel EQ: an equalizer plug-in with a live spectrum and up to 24 bands" width="100%">
</p>

# Uriel EQ

[![Tests](https://github.com/benwolf21/uriel-eq/actions/workflows/tests.yml/badge.svg)](https://github.com/benwolf21/uriel-eq/actions/workflows/tests.yml)

An equalizer plug-in for macOS that I designed and built: up to 24 bands, linear phase, dynamic EQ, and a resonance tamer that listens while it plays. Built with JUCE in C++20, as AU, VST3 and a standalone app.

## Hear it

A raw acoustic guitar take I recorded, first bypassed, then through Uriel. Both halves play at the same loudness, so what changes is the EQ, not the volume.

<a href="docs/uriel-ad.mp4"><img src="docs/watch.png" alt="Play the video: a raw guitar take, bypassed, then through Uriel" width="100%"></a>

**[How much bass survives the Vocal Air low cut?](docs/vocal-air.md)** At 50 Hz, LINEAR left 2.89 dB more signal than normal mode in a controlled test. See the measurements, the listening check and the code behind the comparison.

## What it does

- **Up to 24 bands** on one curve: bell, low and high shelf, low and high cut, notch and band-pass, drawn over the live spectrum.
- **Cut slopes** from 6 dB per octave up to a 96 dB brickwall.
- **Dynamic EQ** on any band, with its own threshold, range, attack and release.
- **Auto Resonance** finds frequencies that ring and ducks them as they happen; Reson sets how much, Sharp sets how narrow.
- **Linear phase:** the LINEAR button switches to a linear-phase spectral mode.
- **Match** flattens the curve against the spectrum that is playing now.
- **Character:** Drive (with Off, 2x, 4x, 8x or 16x oversampling), a parallel Clarity air circuit, and a dry/wet Mix.
- **Unmask** ducks the frequencies a sidechain input is using.
- **Auto gain** and input, output and LUFS meters (ITU-R BS.1770-4).
- **Six factory presets:** Init, Vocal Air, Warm Master, Bright & Open, Surgical Clean and Lo-Fi Tape.
- **Two looks:** a neon Hyperfuture look and a calm Classic one, saved with the session.

<p align="center">
  <img src="docs/1-the-curve.png" alt="The curve: up to 24 bands over the live spectrum" width="100%">
  <img src="docs/2-character.png" alt="Character: Drive, Clarity, Reson and Mix" width="100%">
  <img src="docs/3-two-looks.png" alt="Two looks: Hyperfuture and Classic" width="100%">
</p>

## How it's built

- `Source/PluginProcessor.*`: parameters, presets, state saving and the audio path.
- `Source/PluginEditor.*`: the whole interface, drawn in code in both looks.
- `Source/DSP/`: the filters (TPT state-variable sections), the oversampler, Auto Resonance, Unmask, the linear-phase spectral EQ and the meters.
- `Tools/UrielSnapshot.cpp`: plays an audio file through Uriel offline and renders its window, as one picture or as 30 frames a second plus the processed audio. Every picture and the video on this page came from it.

## Build it

You need CMake 3.22 or newer, Xcode's command line tools, and a [JUCE](https://github.com/juce-framework/JUCE) checkout (by default in `~/Developer/JUCE`).

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DJUCE_PATH=/path/to/JUCE
cmake --build build --target Uriel_AU Uriel_VST3 Uriel_Standalone
```

The plug-ins land in `build/Uriel_artefacts/Release/`.

To render a picture of Uriel playing a file, using a factory preset (0 to 5) and a look (0 = Hyperfuture, 1 = Classic):

```bash
cmake --build build --target UrielSnapshot
build/UrielSnapshot_artefacts/Release/UrielSnapshot out.png song.wav 1 0
```

Add `--frames` and give a folder instead of `out.png` to get every frame and a 24-bit stereo `audio.wav`. Choose a new output name on a volume that supports hard links. The renderer refuses to replace an existing PNG or WAV. If a render stops partway through, completed frames may remain. Retry in a fresh folder.

**En français** · Choisissez un nouveau nom de fichier ou un dossier vide sur un volume qui prend en charge les liens physiques. Le rendu conserve les fichiers existants. Après une interruption, certains fichiers PNG peuvent déjà être présents. Relancez le rendu dans un nouveau dossier.

The [offline export tests](Tools/test_snapshot.py) generate a stereo clip one sample longer than a video frame at 48 kHz. They check the final sample count, both images and existing-file protection, including an output path that points to the recording itself.

```bash
python3 Tools/test_snapshot.py build/UrielSnapshot_artefacts/Release/UrielSnapshot
```

## Checking bypass timing

Build and run the `UrielBandTests` target using the [macOS test workflow](.github/workflows/tests.yml). The stereo test feeds different signals into each channel and compares every sample with the input delayed by the latency reported at setup. It checks the leading silence and the delayed tail in both normal and linear-phase modes at 44.1, 48 and 96 kHz. A separate 48 kHz run includes 65,536-frame offline blocks.

This caught two defects. At the default oversampling setting the processor reported 47 samples at setup and 58 after the first block. A block as long as the delay buffer could also skip compensation entirely. These checks exercise the processor offline. Host automation and listening tests remain separate.
